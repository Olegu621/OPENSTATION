use super::*;
use std::time::{Duration, Instant};

struct Frame {
    epoch: usize,
    rows: [AtomicUsize; 137],
    lanes: AtomicUsize,
}

unsafe extern "C" fn calculate(input: *mut c_void, lane: u32, width: u32) {
    // SAFETY: the test waits for all its lanes before reusing a frame.
    let f = unsafe { &*input.cast::<Frame>() };
    let chunk = f.rows.len().div_ceil(width as usize);
    for row in f.rows.iter().skip(lane as usize * chunk).take(chunk) {
        row.fetch_add(f.epoch, Ordering::Relaxed);
    }
    f.lanes.fetch_or(1 << lane, Ordering::Relaxed);
}

fn wait_idle(pool: &Pool) {
    let end = Instant::now() + Duration::from_secs(3);
    while pool.batch.generation.waiting.load(Ordering::SeqCst) != pool.handles.len() {
        assert!(Instant::now() < end, "idle workers must block");
        thread::sleep(Duration::from_millis(1));
    }
}

#[test]
fn no_skipped_or_duplicate_rows_across_parking_and_counter_wrap() {
    for width in [1, 2, 4] {
        let mut pool = Pool::new(width, calculate);
        assert_eq!(pool.handles.len(), width as usize - 1);
        pool.generation = STOP - 100;
        let mut frame = Frame {
            epoch: 0,
            rows: std::array::from_fn(|_| AtomicUsize::new(0)),
            lanes: AtomicUsize::new(0),
        };
        for epoch in 1..=2400 {
            if epoch % 181 == 1 {
                wait_idle(&pool);
            }
            frame.epoch = epoch;
            // SAFETY: all worker writes are confined to this live frame.
            unsafe { pool.dispatch(std::ptr::addr_of_mut!(frame).cast()) };
            assert_eq!(frame.lanes.swap(0, Ordering::Relaxed), (1 << width) - 1);
            for row in &frame.rows {
                assert_eq!(row.swap(0, Ordering::Relaxed), epoch);
            }
        }
        wait_idle(&pool);
    }
}

#[test]
fn drop_before_first_batch_wakes_all_lanes() {
    for n in 0..24 {
        let pool = Pool::new(3, calculate);
        assert_eq!(pool.handles.len(), 2);
        if n % 2 == 0 {
            wait_idle(&pool);
        }
        drop(pool);
    }
}
