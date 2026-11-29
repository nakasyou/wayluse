use serde_json::Value;
use std::io::{self, ErrorKind, Read, Write};

pub const MAX_FRAME_BYTES: usize = 16 * 1024 * 1024;

pub fn encode_frame(msg: &Value) -> io::Result<Vec<u8>> {
    let body =
        serde_json::to_vec(msg).map_err(|e| io::Error::new(ErrorKind::InvalidData, e.to_string()))?;
    if body.len() > MAX_FRAME_BYTES {
        return Err(io::Error::new(
            ErrorKind::InvalidInput,
            format!("frame length {} exceeds limit {}", body.len(), MAX_FRAME_BYTES),
        ));
    }
    let mut out = Vec::with_capacity(4 + body.len());
    out.extend_from_slice(&(body.len() as u32).to_le_bytes());
    out.extend_from_slice(&body);
    Ok(out)
}

pub fn write_frame<W: Write>(w: &mut W, msg: &Value) -> io::Result<()> {
    let bytes = encode_frame(msg)?;
    w.write_all(&bytes)?;
    w.flush()
}

pub fn read_frame<R: Read>(r: &mut R) -> io::Result<Option<Value>> {
    let mut header = [0u8; 4];
    let mut read_so_far = 0;
    while read_so_far < 4 {
        match r.read(&mut header[read_so_far..]) {
            Ok(0) => {
                if read_so_far == 0 {
                    return Ok(None);
                }
                return Err(io::Error::new(
                    ErrorKind::UnexpectedEof,
                    "truncated 4-byte frame header",
                ));
            }
            Ok(n) => read_so_far += n,
            Err(e) if e.kind() == ErrorKind::Interrupted => continue,
            Err(e) => return Err(e),
        }
    }

    let len = u32::from_le_bytes(header) as usize;
    if len == 0 || len > MAX_FRAME_BYTES {
        return Err(io::Error::new(
            ErrorKind::InvalidData,
            format!("invalid frame length: {len}"),
        ));
    }

    let mut body = vec![0u8; len];
    r.read_exact(&mut body)?;
    let val = serde_json::from_slice(&body)
        .map_err(|e| io::Error::new(ErrorKind::InvalidData, format!("invalid JSON frame: {e}")))?;
    Ok(Some(val))
}
