//! Match only the reply to this POST. An SSE server may leave the stream
//! open after delivering a result or send progress notifications first.
use crate::service::post::Error;
use serde_json::Value;
use std::io::{BufRead, BufReader, Read};

const MAX_BODY: usize = 512 * 1024;

fn message(raw: &[u8], id: u64) -> Result<Option<Value>, Error> {
    let v: Value = serde_json::from_slice(raw).map_err(|_| Error::Protocol)?;
    if v["jsonrpc"] != "2.0" {
        return Err(Error::Protocol);
    }
    if v["id"].as_u64() != Some(id) {
        return Ok(None);
    }
    if v.get("method").is_some() || v.get("result").is_some() == v.get("error").is_some() {
        return Err(Error::Protocol);
    }
    Ok(Some(v))
}

pub(super) fn read(body: impl Read, mime: &str, id: u64) -> Result<Value, Error> {
    let mime = mime.split(';').next().unwrap_or("").trim();
    let mut src = body.take(MAX_BODY as u64 + 1);
    let mut data = Vec::new();
    if mime.eq_ignore_ascii_case("application/json") {
        src.read_to_end(&mut data).map_err(|_| Error::Network)?;
        if data.len() > MAX_BODY {
            return Err(Error::Protocol);
        }
        return message(&data, id)?.ok_or(Error::Protocol);
    }
    if !mime.eq_ignore_ascii_case("text/event-stream") {
        return Err(Error::Protocol);
    }
    let mut r = BufReader::new(src);
    let mut line = Vec::new();
    let mut read = 0;
    loop {
        line.clear();
        let n = r.read_until(b'\n', &mut line).map_err(|_| Error::Network)?;
        read += n;
        if read > MAX_BODY || n == 0 {
            return Err(Error::Protocol);
        }
        if read == n && line.starts_with(b"\xef\xbb\xbf") {
            line.drain(..3);
        }
        if line.last() == Some(&b'\n') {
            line.pop();
        }
        if line.last() == Some(&b'\r') {
            line.pop();
        }
        if line.is_empty() {
            if !data.is_empty() {
                if let Some(v) = message(&data, id)? {
                    return Ok(v);
                }
                data.clear();
            }
        } else if let Some(part) = line.strip_prefix(b"data:") {
            if !data.is_empty() {
                data.push(b'\n');
            }
            data.extend_from_slice(part.strip_prefix(b" ").unwrap_or(part));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::{Chain, Cursor};

    #[test]
    fn sse_stops_at_matching_response_without_eof() {
        struct NoEof;
        impl Read for NoEof {
            fn read(&mut self, _: &mut [u8]) -> std::io::Result<usize> {
                panic!("read past completed event")
            }
        }
        let bytes=b"\xef\xbb\xbf: ping\r\n\r\ndata: {\"jsonrpc\":\"2.0\",\"method\":\"notifications/progress\"}\n\ndata: {\"jsonrpc\":\"2.0\",\"id\":2,\"result\":42}\r\n\r\nevent: message\r\ndata: {\"jsonrpc\":\"2.0\",\"id\":3,\r\ndata: \"result\":{\"tools\":[]}}\r\n\r\n";
        let pipe: Chain<_, _> = Cursor::new(bytes).chain(NoEof);
        assert!(
            read(pipe, "Text/Event-Stream; charset=utf-8", 3).unwrap()["result"]["tools"]
                .is_array()
        );
    }

    #[test]
    fn incomplete_overlong_or_mismatched_results_never_acknowledge_an_action() {
        let valid = br#"{"jsonrpc":"2.0","id":9,"result":{}}"#;
        assert!(read(&valid[..], "application/json", 9).is_ok());
        assert!(read(&valid[..], "application/json", 8).is_err());
        assert!(read(&valid[..], "text/html", 9).is_err());
        let mut frame = b"data: ".to_vec();
        frame.extend(valid);
        frame.push(b'\n');
        assert!(read(&frame[..], "text/event-stream", 9).is_err());
        for packet in [
            br#"{"id":9,"result":{}}"# as &[u8],
            br#"{"jsonrpc":"2.0","id":"9","result":{}}"#,
            br#"{"jsonrpc":"2.0","id":9,"error":{},"result":{}}"#,
            br#"{"jsonrpc":"2.0","id":9,"method":"server","result":{}}"#,
        ] {
            assert!(read(packet, "application/json", 9).is_err());
        }
        assert!(read(std::io::repeat(b' '), "text/event-stream", 9).is_err());
        assert!(read(std::io::repeat(b' '), "application/json", 9).is_err());
    }
}
