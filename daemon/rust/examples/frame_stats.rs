//! Analyze a saved Android "dumpsys gfxinfo ... framestats" capture.
//! Report the compositor interval separately from work on the UI thread.
use std::io;
fn describe(label: &str, mut v: Vec<u64>) {
    if v.is_empty() {
        return;
    }
    v.sort_unstable();
    let at = |q: usize| v[(v.len() - 1) * q / 100] as f64 / 1e6;
    let misses = v.iter().filter(|n| **n > 16_666_667).count();
    println!(
        "{label:10} median={:6.2} p90={:6.2} p95={:6.2} p99={:6.2} ms >16.67={misses}/{}",
        at(50),
        at(90),
        at(95),
        at(99),
        v.len()
    );
}
fn main() -> io::Result<()> {
    for name in std::env::args().skip(1) {
        let s = std::fs::read_to_string(&name)?;
        println!("{name}");
        for win in s.split("Window: ").filter(|v| {
            v.lines()
                .next()
                .unwrap_or("")
                .contains("SetupWizardActivity")
        }) {
            let mut rows = win.lines().skip_while(|l| !l.starts_with("Flags,"));
            let Some(title) = rows.next() else { continue };
            let names = title.split(',').collect::<Vec<_>>();
            let col = |key: &str| names.iter().position(|v| *v == key);
            let frames: Vec<Vec<u64>> = rows
                .take_while(|l| !l.contains("PROFILEDATA"))
                .filter(|l| l.starts_with("0,"))
                .map(|l| {
                    l.trim_end_matches(',')
                        .split(',')
                        .map(|x| x.parse().unwrap_or(0))
                        .collect::<Vec<_>>()
                })
                .filter(|v| v.len() >= names.len() - 1 && v[1] > 0)
                .collect();
            if frames.is_empty() {
                continue;
            }
            for (label, beg, end) in [
                ("vsync", "IntendedVsync", "DrawStart"),
                ("UI", "DrawStart", "SyncQueued"),
                ("sync", "SyncQueued", "SyncStart"),
                ("submit", "SyncStart", "SwapBuffers"),
                ("swap", "SwapBuffers", "FrameCompleted"),
                ("total", "IntendedVsync", "FrameCompleted"),
            ] {
                if let (Some(i), Some(j)) = (col(beg), col(end)) {
                    describe(
                        label,
                        frames
                            .iter()
                            .filter_map(|r| r.get(j)?.checked_sub(*r.get(i)?))
                            .collect(),
                    );
                }
            }
            if let Some(i) = col("FrameCompleted") {
                let spans = frames
                    .windows(2)
                    .filter_map(|r| r[1].get(i)?.checked_sub(*r[0].get(i)?))
                    .collect::<Vec<_>>();
                let ns = spans.iter().sum::<u64>();
                if ns > 0 {
                    println!(
                        "submitted {:.2} frames/s",
                        spans.len() as f64 * 1e9 / ns as f64
                    );
                }
                describe("interval", spans);
            }
        }
    }
    Ok(())
}
