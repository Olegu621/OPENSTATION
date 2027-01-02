//! Streamable HTTP subset used by Home Assistant. Only discovery is
//! repeatable. A missing reply to a device action can mean it already ran.
use crate::service::post::{self, Error};
use serde_json::{Value, json};
use std::time::{Duration, Instant};

const CURRENT: &str = "2025-06-18";
const PAGES: usize = 8;
const TOOLS: usize = 128;

pub(super) struct Access<'a> {
    pub url: &'a str,
    pub token: &'a str,
    pub cancelled: &'a dyn Fn() -> bool,
}

pub(super) struct Session {
    http: ureq::Agent,
    session: Option<String>,
    version: Option<String>,
    seq: u64,
}

impl Default for Session {
    fn default() -> Self {
        Self {
            http: post::client(Duration::from_secs(8)),
            session: None,
            version: None,
            seq: 0,
        }
    }
}

impl Session {
    fn reset(&mut self) {
        self.session = None;
        self.version = None;
        self.http = post::client(Duration::from_secs(8));
    }

    fn send(
        &mut self,
        access: &Access<'_>,
        method: &str,
        params: Value,
        notify: bool,
    ) -> Result<Value, Error> {
        let initialize = method == "initialize";
        let mut msg = json!({"jsonrpc":"2.0","method":method});
        if !params.is_null() {
            msg["params"] = params;
        }
        if !notify {
            self.seq = self.seq.wrapping_add(1).max(1);
            msg["id"] = Value::from(self.seq);
        }
        let id = self.seq;
        let agent = &self.http;
        let url = access.url;
        let token = access.token;
        let version = self.version.as_deref();
        let session = self.session.as_deref();
        let (reply, assigned) = post::interruptible(agent, access.cancelled, || {
            let mut req = agent
                .post(url)
                .header("Content-Type", "application/json")
                .header("Accept", "application/json, text/event-stream")
                .header("Accept-Encoding", "identity");
            if !token.is_empty() {
                req = req.header("Authorization", format!("Bearer {token}"));
            }
            if let Some(version) = version {
                req = req.header("MCP-Protocol-Version", version);
            }
            if let Some(session) = session {
                req = req.header("Mcp-Session-Id", session);
            }
            let mut res = post::checked(req.send(msg.to_string().as_bytes()))?;
            let mut ids = res.headers().get_all("mcp-session-id").iter();
            let assigned = if let Some(header) = ids.next() {
                let v = header.to_str().map_err(|_| Error::Protocol)?;
                if v.is_empty()
                    || v.len() > 512
                    || !v.bytes().all(|b| b.is_ascii_graphic())
                    || ids.next().is_some()
                    || (!initialize && session != Some(v))
                {
                    return Err(Error::Protocol);
                }
                Some(v.to_owned())
            } else {
                None
            };
            if notify {
                return Ok((Value::Null, None));
            }
            let mime = res
                .headers()
                .get("content-type")
                .and_then(|v| v.to_str().ok())
                .ok_or(Error::Protocol)?
                .to_owned();
            let reply = super::stream::read(res.body_mut().as_reader(), &mime, id)?;
            Ok((reply, assigned))
        })?;
        if initialize {
            self.session = assigned;
        }
        Ok(reply)
    }

    fn initialize(&mut self, access: &Access<'_>) -> Result<(), Error> {
        if self.version.is_some() {
            return Ok(());
        }
        let params = json!({
            "protocolVersion":CURRENT,"capabilities":{},
            "clientInfo":{"name":"OpenStation","version":env!("CARGO_PKG_VERSION")}
        });
        let result = self.send(access, "initialize", params, false)?;
        let version = result["result"]["protocolVersion"]
            .as_str()
            .ok_or(Error::Protocol)?;
        if !matches!(version, CURRENT | "2025-03-26" | "2025-11-25")
            || !result["result"]["capabilities"]["tools"].is_object()
        {
            return Err(Error::Protocol);
        }
        self.version = Some(version.to_owned());
        self.send(access, "notifications/initialized", Value::Null, true)?;
        Ok(())
    }

    fn pages(&mut self, access: &Access<'_>) -> Result<Vec<Value>, Error> {
        self.initialize(access)?;
        let mut cursors = Vec::<String>::new();
        let mut rows = Vec::new();
        let mut bytes = 0;
        for _ in 0..PAGES {
            let params = cursors
                .last()
                .map_or_else(|| json!({}), |c| json!({"cursor":c}));
            let mut reply = self.send(access, "tools/list", params, false)?;
            let result = reply
                .get_mut("result")
                .filter(|r| r.is_object())
                .ok_or(Error::Protocol)?;
            let page = result
                .get_mut("tools")
                .and_then(Value::as_array_mut)
                .ok_or(Error::Protocol)?;
            if rows.len() + page.len() > TOOLS {
                return Err(Error::Protocol);
            }
            bytes += page.iter().map(|t| t.to_string().len()).sum::<usize>();
            if bytes > 512 * 1024 {
                return Err(Error::Protocol);
            }
            rows.append(page);
            let Some(next) = result.get("nextCursor").filter(|n| !n.is_null()) else {
                return Ok(rows);
            };
            let cursor = next.as_str().ok_or(Error::Protocol)?;
            if cursor.is_empty() {
                return Ok(rows);
            }
            if cursor.len() > 2048 || cursors.iter().any(|v| v == cursor) {
                return Err(Error::Protocol);
            }
            cursors.push(cursor.to_owned());
        }
        Err(Error::Protocol)
    }

    pub(super) fn list(&mut self, access: &Access<'_>) -> Result<Vec<Value>, Error> {
        let start = Instant::now();
        let bounded = Access {
            cancelled: &|| (access.cancelled)() || start.elapsed() > Duration::from_secs(8),
            ..*access
        };
        let mut rows = self.pages(&bounded);
        if matches!(rows, Err(Error::Status(404))) && self.session.is_some() {
            // Recover only a previously issued session. Throw away every page
            // from the expired session before restarting discovery.
            self.reset();
            rows = self.pages(&bounded);
        }
        if rows.is_err() {
            self.reset();
        }
        rows
    }

    pub(super) fn call(
        &mut self,
        access: &Access<'_>,
        name: &str,
        args: Value,
    ) -> Result<Value, Error> {
        // Discovery owns recovery. Never replay a command, even for an
        // expired session, a redirect or an ambiguous network error.
        if self.version.is_none() || (access.cancelled)() {
            return Err(Error::Interrupted);
        }
        let result = self.send(
            access,
            "tools/call",
            json!({"name":name,"arguments":args}),
            false,
        );
        if result.is_err() {
            self.reset();
        }
        result
    }
}
