//! Small, bounded snapshots. Names come from /proc/<n>/stat; never read
//! cmdline, environment, user directories or socket peer addresses.
use serde_json::{Value, json};
use std::collections::BTreeMap;
use std::fs;
use std::io::Read;
use std::path::Path;
use std::sync::Mutex;
use std::time::{Duration, Instant};

fn small(path: impl AsRef<Path>, limit: usize) -> Option<String> {
    let mut b = Vec::new();
    fs::File::open(path)
        .ok()?
        .take(limit as u64 + 1)
        .read_to_end(&mut b)
        .ok()?;
    (b.len() <= limit).then(|| String::from_utf8_lossy(&b).trim().to_owned())
}
fn rounded(value: f64) -> f64 {
    (value * 10.0).round() / 10.0
}
#[derive(Clone, Copy, Debug, PartialEq)]
struct Ticks {
    total: u64,
    idle: u64,
}
impl Ticks {
    fn parse(line: &str) -> Option<(&str, Self)> {
        let mut data = line.split_ascii_whitespace();
        let name = data.next()?;
        if !name
            .strip_prefix("cpu")?
            .bytes()
            .all(|c| c.is_ascii_digit())
        {
            return None;
        }
        let counters = data
            .take(8)
            .map(str::parse::<u64>)
            .collect::<Result<Vec<_>, _>>()
            .ok()?;
        let idle = counters
            .get(3)?
            .checked_add(*counters.get(4).unwrap_or(&0))?;
        let total = counters
            .iter()
            .try_fold(0u64, |sum, &v| sum.checked_add(v))?;
        Some((name, Self { total, idle }))
    }
    fn percent(self, old: &Self) -> Option<f64> {
        let total = self.total.checked_sub(old.total)?;
        let busy = total.checked_sub(self.idle.checked_sub(old.idle)?)?;
        (total != 0).then(|| rounded(100.0 * busy as f64 / total as f64))
    }
}
fn memory(text: &str) -> Value {
    let fields = text
        .lines()
        .filter_map(|s| {
            let (k, v) = s.split_once(':')?;
            let kib = v.split_ascii_whitespace().next()?.parse::<u64>().ok()?;
            Some((k, kib.checked_mul(1024)?))
        })
        .collect::<BTreeMap<_, _>>();
    let remaining = fields.get("MemAvailable").or_else(|| fields.get("MemFree"));
    let used = fields
        .get("MemTotal")
        .zip(remaining)
        .and_then(|(a, b)| a.checked_sub(*b));
    json!({"total":fields.get("MemTotal"),"available":remaining,"used":used,
           "swapTotal":fields.get("SwapTotal"),"swapFree":fields.get("SwapFree")})
}
fn network(text: &str) -> BTreeMap<String, [u64; 2]> {
    text.lines()
        .filter_map(|line| {
            let (id, values) = line.split_once(':')?;
            let id = id.trim();
            if id == "lo" || id.is_empty() || id.len() > 32 {
                return None;
            }
            let mut fields = values.split_ascii_whitespace();
            Some((
                id.into(),
                [fields.next()?.parse().ok()?, fields.nth(7)?.parse().ok()?],
            ))
        })
        .take(24)
        .collect()
}

#[derive(Debug, PartialEq)]
struct Task {
    pid: u32,
    name: String,
    start: u64,
    ticks: u64,
    rss: u64,
}
fn process(line: &str, page: u64) -> Option<Task> {
    let (pid, s) = line.split_once(" (")?;
    let (name, s) = s.rsplit_once(") ")?;
    let fields = s.split_ascii_whitespace().take(22).collect::<Vec<_>>();
    let num = |n: usize| fields.get(n)?.parse::<u64>().ok();
    Some(Task {
        pid: pid.parse().ok()?,
        name: name.chars().filter(|c| !c.is_control()).take(48).collect(),
        start: num(19)?,
        ticks: num(11)?.checked_add(num(12)?)?,
        rss: num(21)?.checked_mul(page)?,
    })
}

#[derive(Default)]
struct History {
    cpu: BTreeMap<String, Ticks>,
    network: BTreeMap<String, [u64; 2]>,
    tasks: BTreeMap<(u32, u64), u64>,
    network_at: Option<Instant>,
    tasks_at: Option<Instant>,
    full: Option<(Instant, Value)>,
    light: Option<(Instant, Value)>,
}
#[derive(Default)]
pub struct Monitor(Mutex<History>);
impl Monitor {
    pub fn snapshot(&self, full: bool) -> Value {
        let Ok(mut h) = self.0.try_lock() else {
            return json!({"ok":false,"error":"sampling"});
        };
        let now = Instant::now();
        if let Some((at, data)) = if full { &h.full } else { &h.light } {
            if at.elapsed() < Duration::from_secs(if full { 2 } else { 1 }) {
                return data.clone();
            }
        }
        let mut data = if let Some((_, data)) = h
            .light
            .as_ref()
            .filter(|(at, _)| at.elapsed() < Duration::from_secs(1))
        {
            data.clone()
        } else {
            let data = h.light(now);
            h.light = Some((now, data.clone()));
            data
        };
        if full {
            data["processes"] = h.tasks(now);
            h.full = Some((now, data.clone()));
        }
        data
    }
}
impl History {
    fn light(&mut self, now: Instant) -> Value {
        let current = small("/proc/stat", 65536)
            .unwrap_or_default()
            .lines()
            .filter_map(Ticks::parse)
            .take(65)
            .map(|(k, v)| (k.to_owned(), v))
            .collect::<BTreeMap<_, _>>();
        let cpu=current.iter().map(|(id,t)|json!({"id":id,"percent":self.cpu.get(id).and_then(|prev|t.percent(prev))})).collect::<Vec<_>>();
        self.cpu = current;
        let net = network(&small("/proc/net/dev", 32768).unwrap_or_default());
        let delta = self
            .network_at
            .replace(now)
            .map(|t| now.duration_since(t).as_secs_f64());
        let rates = net
            .iter()
            .map(|(id, row)| {
                let rate = |i: usize| -> Option<u64> {
                    let diff = row[i].checked_sub(self.network.get(id)?[i])?;
                    Some((diff as f64 / delta?) as u64)
                };
                json!({"id":id,"rx":row[0],"tx":row[1],"down":rate(0),"up":rate(1)})
            })
            .collect::<Vec<_>>();
        self.network = net;
        let temp=(0..16).filter_map(|n|{
            let path=format!("/sys/class/thermal/thermal_zone{n}");
            let t=small(format!("{path}/temp"),32)?.parse::<f64>().ok()?;
            let value=if t.abs()>=1000.0 {t/1000.0}else{t};
            if !(-40.0..=160.0).contains(&value){return None;}
            Some(json!({"name":small(format!("{path}/type"),64).unwrap_or_else(||format!("#{n}")),"degrees":rounded(value)}))
        }).collect::<Vec<_>>();
        let disks=[c"/data",c"/system",c"/storage/emulated/0"].iter().filter_map(|path|{
            let mut s=std::mem::MaybeUninit::<libc::statvfs>::zeroed();
            // SAFETY: path is a NUL-terminated constant. Only inspect the
            // output structure after the platform confirms success.
            let st=unsafe{if libc::statvfs(path.as_ptr(),s.as_mut_ptr())!=0{return None;} s.assume_init()};
            let unit=st.f_frsize as u64;
            Some(json!({"mount":path.to_str().ok()?,"available":unit.checked_mul(st.f_bavail as u64)?,
                "total":unit.checked_mul(st.f_blocks as u64)?}))
        }).collect::<Vec<_>>();
        json!({"ok":true,"cpu":cpu,"memory":memory(&small("/proc/meminfo",32768).unwrap_or_default()),
            "network":rates,"temperature":temp,"storage":disks})
    }

    fn tasks(&mut self, now: Instant) -> Value {
        let Ok(root) = fs::read_dir("/proc") else {
            return Value::Null;
        };
        let (hz, page) = unsafe {
            (
                libc::sysconf(libc::_SC_CLK_TCK),
                libc::sysconf(libc::_SC_PAGESIZE),
            )
        };
        if hz <= 0 || page <= 0 {
            return Value::Null;
        }
        let dt = self
            .tasks_at
            .replace(now)
            .map(|v| now.duration_since(v).as_secs_f64());
        let mut current = BTreeMap::new();
        let mut rows = Vec::new();
        for entry in root.flatten().take(2048) {
            if !entry
                .file_name()
                .as_encoded_bytes()
                .iter()
                .all(u8::is_ascii_digit)
            {
                continue;
            }
            let Some(task) =
                small(entry.path().join("stat"), 4096).and_then(|v| process(&v, page as u64))
            else {
                continue;
            };
            let key = (task.pid, task.start);
            let cpu = self.tasks.get(&key).and_then(|v| {
                Some(rounded(
                    100.0 * task.ticks.checked_sub(*v)? as f64 / (hz as f64 * dt?),
                ))
            });
            current.insert(key, task.ticks);
            rows.push((cpu, task));
        }
        self.tasks = current;
        rows.sort_unstable_by(|(a, ta), (b, tb)| {
            b.unwrap_or(0.0)
                .total_cmp(&a.unwrap_or(0.0))
                .then_with(|| tb.rss.cmp(&ta.rss))
        });
        Value::Array(
            rows.into_iter()
                .take(128)
                .map(|(cpu, t)| json!({"pid":t.pid,"name":t.name,"rss":t.rss,"cpu":cpu}))
                .collect(),
        )
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn cpu_idle_iowait_and_counter_reset() {
        let (_, t) = Ticks::parse("cpu0   5 1 4 25 5 0 0 0 3 2").unwrap();
        assert_eq!(t.total, 40);
        let (_, b) = Ticks::parse("cpu0  15 1 4 48 12 0 0 0").unwrap();
        assert_eq!(b.percent(&t), Some(25.0));
        assert_eq!(t.percent(&b), None);
        assert!(Ticks::parse("cpux  15 1 4 0").is_none());
        assert_eq!(b.percent(&b), None);
    }
    #[test]
    fn no_counter_or_hidden_file_is_not_zero() {
        assert!(memory("")["used"].is_null());
        let data = memory("MemTotal: 1040 kB\nMemAvailable: 40 kB\nSwapFree: 0 kB");
        assert_eq!(data["used"], 1024000);
        assert_eq!(data["swapFree"], 0);
        let net = network("lo: 92 0 0 0 0 0 0 0 70\neth0: 123 0 0 0 0 0 0 0 456 0");
        assert_eq!(net.len(), 1);
        assert_eq!(net["eth0"], [123, 456]);
    }
    #[test]
    fn process_names_may_contain_spaces_or_parentheses() {
        let p = process(
            "345 (hello ) (android)) R 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25",
            4096,
        )
        .unwrap();
        assert_eq!(p.name, "hello ) (android)");
        assert_eq!((p.pid, p.start, p.ticks, p.rss), (345, 22, 29, 98304));
        assert!(process("456 (gone) S 32", 4096).is_none());
    }
    #[test]
    fn device_snapshot_is_bounded_and_cached() {
        let m = Monitor::default();
        let data = m.snapshot(true);
        assert_eq!(data["ok"], true);
        assert!(data["cpu"].as_array().unwrap().len() > 1);
        assert!(data["processes"].as_array().unwrap().len() <= 128);
        assert!(data["memory"]["total"].as_u64().unwrap() > 1024);
        assert!(data.to_string().len() < 256 * 1024);
        assert_eq!(data, m.snapshot(true));
    }
}
