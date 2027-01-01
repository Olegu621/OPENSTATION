//! Small loopback peer for integration tests on Windows and real stations.
//! Observe all requests, including unexpected retries after an error.
use serde_json::Value;
use std::{
    io::{BufRead, BufReader, Write},
    net::{TcpListener, TcpStream},
    thread,
    time::Duration,
};

pub(crate) struct Request {
    pub line: String,
    pub headers: Vec<(String, String)>,
    pub body: Vec<u8>,
}
impl Request {
    pub fn header(&self, name: &str) -> Option<&str> {
        self.headers
            .iter()
            .find(|(k, _)| k.eq_ignore_ascii_case(name))
            .map(|(_, v)| v.as_str())
    }
    pub fn json(&self) -> Value {
        serde_json::from_slice(&self.body).unwrap()
    }
}

fn parse(mut input: impl BufRead, line: String) -> Request {
    let mut r = Request {
        line: line.trim().into(),
        headers: vec![],
        body: vec![],
    };
    loop {
        let mut header = String::new();
        assert_ne!(input.read_line(&mut header).unwrap(), 0);
        if header.trim().is_empty() {
            break;
        }
        let (key, value) = header.split_once(':').unwrap();
        r.headers
            .push((key.to_lowercase(), value.trim().to_owned()));
    }
    let size = r.header("content-length").unwrap_or("0").parse().unwrap();
    assert!(size < 10 * 1024 * 1024);
    r.body.resize(size, 0);
    input.read_exact(&mut r.body).unwrap();
    r
}

pub(crate) fn reply(s: &mut TcpStream, status: u16, headers: &str, body: &[u8]) {
    let _ = write!(
        s,
        "HTTP/1.1 {status} Test\r\nConnection: close\r\nContent-Length: {}\r\n{headers}\r\n",
        body.len()
    );
    let _ = s.write_all(body);
}

pub(crate) struct Peer {
    pub url: String,
    worker: Option<thread::JoinHandle<Vec<Request>>>,
}
impl Peer {
    pub fn start(mut handle: impl FnMut(usize, &Request, &mut TcpStream) + Send + 'static) -> Self {
        let listener = TcpListener::bind(("127.0.0.1", 0)).unwrap();
        let url = format!("http://{}", listener.local_addr().unwrap());
        let worker = thread::spawn(move || {
            let mut requests = vec![];
            for s in listener.incoming() {
                let Ok(mut s) = s else { break };
                s.set_read_timeout(Some(Duration::from_secs(3))).unwrap();
                s.set_write_timeout(Some(Duration::from_secs(3))).unwrap();
                let mut input = BufReader::new(&s);
                let mut line = String::new();
                if input.read_line(&mut line).unwrap_or(0) == 0 {
                    continue;
                }
                if line == "stop\n" {
                    break;
                }
                let request = parse(input, line);
                handle(requests.len(), &request, &mut s);
                requests.push(request);
            }
            requests
        });
        Self {
            url,
            worker: Some(worker),
        }
    }
    pub fn finish(mut self) -> Vec<Request> {
        self.wake();
        self.worker.take().unwrap().join().unwrap()
    }
    fn wake(&self) {
        if let Ok(mut s) = TcpStream::connect(&self.url[7..]) {
            let _ = s.write_all(b"stop\n");
        }
    }
}
impl Drop for Peer {
    fn drop(&mut self) {
        if let Some(worker) = self.worker.take() {
            self.wake();
            let _ = worker.join();
        }
    }
}
