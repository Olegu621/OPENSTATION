//! Prepare a clean, separate build directory from an existing Kvant source tree.
use std::io::{self, Error};
use std::path::PathBuf;
use std::{env, fs};

fn adapt(source: &str) -> io::Result<String> {
    let (header, rest) = source
        .split_once("struct Pool {")
        .ok_or_else(|| Error::other("missing worker pool"))?;
    let (pool, tail) = rest
        .split_once("static Pool g_pool;")
        .ok_or_else(|| Error::other("missing pool instance"))?;
    if !pool.contains("job_seq.fetch_add(")
        || !pool.contains("done_cnt.fetch_add(")
        || !tail.contains("g_pool.run(m, x, xq, xsc, y);")
        || tail.contains("struct Pool {")
    {
        return Err(Error::other("incompatible Kvant pool"));
    }
    let adapter = include_str!("../adapter.inc");
    Ok(format!("{header}{adapter}\nstatic Pool g_pool;{tail}"))
}

fn main() -> io::Result<()> {
    let [input, output]: [PathBuf; 2] = env::args_os()
        .skip(1)
        .map(PathBuf::from)
        .collect::<Vec<_>>()
        .try_into()
        .map_err(|_| Error::other("expected <native source directory> <new output directory>"))?;
    let server = fs::read(input.join("kvant_server.cpp"))?;
    let infer = adapt(&fs::read_to_string(input.join("kvant_infer.cpp"))?)?;
    // Never edit the original, copy weights, or replace a prior build.
    fs::create_dir(&output)?;
    fs::write(output.join("kvant_infer.cpp"), infer)?;
    fs::write(output.join("kvant_server.cpp"), server)
}

#[test]
fn rejects_another_pool_implementation() {
    assert!(adapt("struct Pool {}; static Pool g_pool;").is_err());
    let fixture = "head\nstruct Pool { job_seq.fetch_add(1); done_cnt.fetch_add(1); };\nstatic Pool g_pool;\ng_pool.run(m, x, xq, xsc, y);";
    let result = adapt(fixture).unwrap();
    assert!(result.starts_with("head\n"));
    assert!(!result.contains("job_seq"));
    assert_eq!(result.matches("static Pool g_pool;").count(), 1);
    assert!(result.ends_with("g_pool.run(m, x, xq, xsc, y);"));
}
