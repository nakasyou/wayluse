use crate::daemon::{DaemonState, accept_unix};
use crate::mcp_tokens::TokenStore;
use crate::wayland_ffi::wayland_stopped;
use http_body_util::{BodyExt, Full, Limited};
use hyper::body::{Bytes, Incoming};
use hyper::header::{ALLOW, AUTHORIZATION, CONTENT_TYPE, HOST, ORIGIN, WWW_AUTHENTICATE};
use hyper::server::conn::http1;
use hyper::service::service_fn;
use hyper::{Method, Request, Response, StatusCode};
use hyper_util::rt::TokioIo;
use std::convert::Infallible;
use std::io;
use std::os::unix::net::UnixStream;
use std::sync::Arc;
use tokio::net::{TcpListener, UnixListener};
use tokio::signal::unix::{SignalKind, signal};
use tokio::sync::{Semaphore, oneshot};

pub(crate) fn run(
    unix: std::os::unix::net::UnixListener,
    http: std::net::TcpListener,
    wayland_exit: Option<oneshot::Receiver<()>>,
    state: Arc<DaemonState>,
    tokens: Option<TokenStore>,
) -> io::Result<()> {
    let tokens = tokens.map(Arc::new);
    unix.set_nonblocking(true)?;
    let addr = http.local_addr()?;
    tokio::runtime::Builder::new_current_thread()
        .enable_io()
        .build()?
        .block_on(async move {
            let unix = UnixListener::from_std(unix)?;
            let http = TcpListener::from_std(http)?;
            let mut terminate = signal(SignalKind::terminate())?;
            let mut interrupt = signal(SignalKind::interrupt())?;
            let mut hangup = signal(SignalKind::hangup())?;
            let mut quit = signal(SignalKind::quit())?;
            let connections = Arc::new(Semaphore::new(64));
            let workers = Arc::new(Semaphore::new(64));
            let wayland_exit = async {
                match wayland_exit {
                    Some(exit) => {
                        let _ = exit.await;
                    }
                    None => std::future::pending().await,
                }
            };
            tokio::pin!(wayland_exit);
            eprintln!("wayluse-daemon: MCP listening on http://{addr}/mcp");

            while !wayland_stopped() {
                tokio::select! {
                    _ = &mut wayland_exit => break,
                    _ = terminate.recv() => break,
                    _ = interrupt.recv() => break,
                    _ = hangup.recv() => break,
                    _ = quit.recv() => break,
                    accepted = unix.accept() => {
                        let (stream, _) = accepted?;
                        let stream: UnixStream = stream.into_std()?;
                        accept_unix(stream, &state);
                    }
                    accepted = async {
                        let permit = Arc::clone(&connections).acquire_owned().await
                            .expect("the listener never closes the semaphore");
                        let (stream, _) = http.accept().await?;
                        Ok::<_, io::Error>((stream, permit))
                    } => {
                        let (stream, permit) = accepted?;
                        let state = Arc::clone(&state);
                        let workers = Arc::clone(&workers);
                        let tokens = tokens.clone();
                        tokio::spawn(async move {
                            let _permit = permit;
                            let service = service_fn(|req| async {
                                Ok::<_, Infallible>(respond(req, addr.port(), Arc::clone(&state), Arc::clone(&workers), tokens.as_deref()).await)
                            });
                            let _ = http1::Builder::new()
                                .header_read_timeout(None)
                                .max_buf_size(16 * 1024)
                                .serve_connection(TokioIo::new(stream), service)
                                .await;
                        });
                    }
                }
            }
            Ok(())
        })
}

type HttpResponse = Response<Full<Bytes>>;

async fn respond(
    req: Request<Incoming>,
    port: u16,
    state: Arc<DaemonState>,
    workers: Arc<Semaphore>,
    tokens: Option<&TokenStore>,
) -> HttpResponse {
    let headers = req.headers();
    let address = format!("127.0.0.1:{port}");
    let localhost = format!("localhost:{port}");
    let allowed_hosts = [address.as_str(), localhost.as_str()];
    if headers.get_all(HOST).iter().count() != 1
        || !headers[HOST]
            .to_str()
            .is_ok_and(|host| allowed_hosts.contains(&host))
        || headers.contains_key(ORIGIN)
    {
        return empty(StatusCode::FORBIDDEN);
    }

    if req.uri().path() != "/mcp" {
        return empty(StatusCode::NOT_FOUND);
    }
    if let Some(tokens) = tokens {
        let mut values = headers.get_all(AUTHORIZATION).iter();
        let bearer = values.next().and_then(|value| value.to_str().ok());
        if values.next().is_some() || !tokens.authorizes(bearer) {
            return Response::builder()
                .status(StatusCode::UNAUTHORIZED)
                .header(WWW_AUTHENTICATE, "Bearer")
                .body(Full::default())
                .unwrap();
        }
    }
    if req.method() != Method::POST {
        let mut response = empty(StatusCode::METHOD_NOT_ALLOWED);
        response
            .headers_mut()
            .insert(ALLOW, "POST".parse().unwrap());
        return response;
    }
    if headers
        .get_all("mcp-protocol-version")
        .iter()
        .any(|version| !version.to_str().is_ok_and(wayluse_mcp::supports_version))
    {
        return empty(StatusCode::BAD_REQUEST);
    }
    if !headers
        .get(CONTENT_TYPE)
        .and_then(|value| value.to_str().ok())
        .is_some_and(|value| {
            value
                .split(';')
                .next()
                .unwrap_or("")
                .trim()
                .eq_ignore_ascii_case("application/json")
        })
    {
        return empty(StatusCode::UNSUPPORTED_MEDIA_TYPE);
    }

    let body = match Limited::new(req.into_body(), wayluse_mcp::MAX_MESSAGE_BYTES)
        .collect()
        .await
    {
        Ok(body) => body.to_bytes(),
        Err(err) if err.is::<http_body_util::LengthLimitError>() => {
            return empty(StatusCode::PAYLOAD_TOO_LARGE);
        }
        Err(_) => return empty(StatusCode::BAD_REQUEST),
    };
    // Native and browser IPC can block. Keep those calls off the I/O loop.
    let Ok(permit) = workers.try_acquire_owned() else {
        return empty(StatusCode::SERVICE_UNAVAILABLE);
    };
    let (reply, result) = oneshot::channel();
    if std::thread::Builder::new()
        .name("daemon-mcp-request".into())
        .spawn(move || {
            let _permit = permit;
            let _ = reply.send(state.handle_mcp(&body));
        })
        .is_err()
    {
        return empty(StatusCode::SERVICE_UNAVAILABLE);
    }
    match result.await {
        Err(_) => empty(StatusCode::INTERNAL_SERVER_ERROR),
        Ok(Some(message)) => Response::builder()
            .header(CONTENT_TYPE, "application/json")
            .body(Full::new(Bytes::from(message.to_string())))
            .unwrap(),
        Ok(None) => empty(StatusCode::ACCEPTED),
    }
}

fn empty(status: StatusCode) -> HttpResponse {
    Response::builder()
        .status(status)
        .body(Full::default())
        .unwrap()
}
