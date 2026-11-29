use sha2::{Digest, Sha256};
use std::fs::{self, File, OpenOptions};
use std::io::{self, Read, Write};
use std::os::unix::fs::{DirBuilderExt, OpenOptionsExt, PermissionsExt};
use std::path::{Path, PathBuf};
use subtle::ConstantTimeEq;

pub(crate) struct TokenStore(PathBuf);

impl TokenStore {
    pub(crate) fn open(path: &Path) -> io::Result<Self> {
        match fs::DirBuilder::new().mode(0o700).create(path) {
            Ok(()) => {}
            Err(err) if err.kind() == io::ErrorKind::AlreadyExists => {}
            Err(err) => return Err(err),
        }
        let metadata = fs::symlink_metadata(path)?;
        if !metadata.is_dir() || metadata.permissions().mode() & 0o077 != 0 {
            return Err(io::Error::new(
                io::ErrorKind::PermissionDenied,
                "token directory must be a private directory (0700)",
            ));
        }
        Ok(Self(path.into()))
    }

    pub(crate) fn authorizes(&self, header: Option<&str>) -> bool {
        let Some((scheme, token)) = header.and_then(|value| value.split_once(' ')) else {
            return false;
        };
        let Some((id, secret)) = token.split_once('.') else {
            return false;
        };
        if !scheme.eq_ignore_ascii_case("Bearer") || !is_hex(id, 32) || !is_hex(secret, 64) {
            return false;
        }
        let mut expected = [0; 32];
        if File::open(self.0.join(id))
            .and_then(|mut file| file.read_exact(&mut expected))
            .is_err()
        {
            return false;
        }
        bool::from(expected.ct_eq(Sha256::digest(token.as_bytes()).as_slice()))
    }

    fn issue(&self) -> io::Result<String> {
        let mut bytes = [0; 48];
        File::open("/dev/urandom")?.read_exact(&mut bytes)?;
        let id = hex(&bytes[..16]);
        let token = format!("{id}.{}", hex(&bytes[16..]));
        let path = self.0.join(id);
        let mut file = OpenOptions::new()
            .write(true)
            .create_new(true)
            .mode(0o600)
            .open(&path)?;
        if let Err(err) = file
            .write_all(&Sha256::digest(token.as_bytes()))
            .and_then(|()| file.sync_all())
        {
            let _ = fs::remove_file(path);
            return Err(err);
        }
        Ok(token)
    }

    fn revoke(&self, id: &str) -> io::Result<()> {
        if !is_hex(id, 32) {
            return Err(io::Error::new(
                io::ErrorKind::InvalidInput,
                "expected a 32-character token ID",
            ));
        }
        fs::remove_file(self.0.join(id))
    }

    fn list(&self) -> io::Result<Vec<String>> {
        let mut ids = Vec::new();
        for entry in fs::read_dir(&self.0)? {
            let entry = entry?;
            if entry.file_type()?.is_file()
                && let Ok(id) = entry.file_name().into_string()
                && is_hex(&id, 32)
            {
                ids.push(id);
            }
        }
        ids.sort_unstable();
        Ok(ids)
    }
}

pub fn run_mcp_token_cli(args: &[String]) -> i32 {
    const USAGE: &str = "usage: wayluse mcp-token --store <directory> issue|list|revoke [id]";
    if matches!(args, [flag] if flag == "--help" || flag == "-h") {
        println!("{USAGE}");
        return 0;
    }
    let [flag, path, command, rest @ ..] = args else {
        eprintln!("{USAGE}");
        return 2;
    };
    if flag != "--store"
        || !matches!(
            (command.as_str(), rest),
            ("issue" | "list", []) | ("revoke", [_])
        )
    {
        eprintln!("{USAGE}");
        return 2;
    }
    let result = TokenStore::open(Path::new(path)).and_then(|store| match command.as_str() {
        "issue" => writeln!(io::stdout().lock(), "{}", store.issue()?),
        "list" => {
            let mut output = io::stdout().lock();
            for id in store.list()? {
                writeln!(output, "{id}")?;
            }
            Ok(())
        }
        _ => store.revoke(&rest[0]),
    });
    if let Err(err) = result {
        eprintln!("wayluse mcp-token: {err}");
        return 1;
    }
    0
}

fn is_hex(value: &str, len: usize) -> bool {
    value.len() == len
        && value
            .bytes()
            .all(|byte| byte.is_ascii_digit() || (b'a'..=b'f').contains(&byte))
}

fn hex(bytes: &[u8]) -> String {
    use std::fmt::Write as _;
    let mut output = String::with_capacity(bytes.len() * 2);
    for byte in bytes {
        write!(output, "{byte:02x}").unwrap();
    }
    output
}
