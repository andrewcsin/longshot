//! `longshot-lift discover --image <dir> [--plan <old plan>] [--check] [--plan-inputs]`: the discovery of the image in
//! `<dir>` (a lift's image folder: image.bin, image.json), with its counts and time. With `--plan`, compared with that
//! plan (the old lifter's, nx2/lift_plan.py); `--check` exits 1 when they differ. `--plan-inputs` takes the entries
//! and hooks from the plan instead of finding them in the image (to tell the walk's differences from the entries').

use std::path::PathBuf;
use std::process::ExitCode;
use std::time::Instant;

struct Args {
    image: PathBuf,
    plan: Option<PathBuf>,
    check: bool,
    plan_inputs: bool,
}

fn parse(args: &[String]) -> Result<Args, String> {
    let mut out = Args { image: PathBuf::new(), plan: None, check: false, plan_inputs: false };
    let mut it = args.iter();
    while let Some(a) = it.next() {
        match a.as_str() {
            "--image" => out.image = it.next().ok_or("--image needs a folder")?.into(),
            "--plan" => out.plan = Some(it.next().ok_or("--plan needs a file")?.into()),
            "--check" => out.check = true,
            "--plan-inputs" => out.plan_inputs = true,
            other => return Err(format!("unknown argument {other:?}")),
        }
    }
    if out.image.as_os_str().is_empty() {
        return Err("--image <dir> is required".into());
    }
    if (out.check || out.plan_inputs) && out.plan.is_none() {
        return Err("--check and --plan-inputs need --plan".into());
    }
    Ok(out)
}

/// The command; `args` are those after `discover`.
pub fn run(args: &[String]) -> ExitCode {
    let a = match parse(args) {
        Ok(a) => a,
        Err(e) => {
            eprintln!("longshot-lift discover: {e}");
            return ExitCode::from(2);
        }
    };
    match discover(&a) {
        Ok(true) => ExitCode::SUCCESS,
        Ok(false) => ExitCode::FAILURE,
        Err(e) => {
            eprintln!("longshot-lift discover: {e}");
            ExitCode::from(2)
        }
    }
}

fn discover(a: &Args) -> Result<bool, Box<dyn std::error::Error>> {
    let t0 = Instant::now();
    let image = image::Image::load(&a.image)?;
    let old = a.plan.as_deref().map(plan::Plan::load).transpose()?;
    let t_read = t0.elapsed();
    let mut inputs = cfg::entries::inputs(&image)?;
    let t_inputs = t0.elapsed() - t_read;
    if let (true, Some(old)) = (a.plan_inputs, &old) {
        inputs.entries =
            old.entries.iter().copied().filter(|e| !old.setjmp_owners.values().flatten().any(|r| r == e)).collect();
        inputs.hooks = old.hooks.clone();
    }
    let t1 = Instant::now();
    let mut d = cfg::Discovery::new(&image, inputs);
    d.run();
    let t_walk = t1.elapsed();
    let new = d.plan(&a.image.join("image.bin"));
    println!(
        "discover: {} entries, {} functions, {} instructions, {} jump tables, {} PLT stubs, {} setjmp owners",
        new.entries.len(),
        new.functions.len(),
        new.functions.values().map(plan::Function::len).sum::<usize>(),
        new.jump_tables.len(),
        new.plt.len(),
        new.setjmp_owners.len()
    );
    let counts: Vec<String> = d.stats.counts.iter().map(|(k, v)| format!("{k} {v}")).collect();
    println!("discover: {}", counts.join(", "));
    println!(
        "discover: read {:.2}s, entries {:.2}s, walks {:.2}s",
        t_read.as_secs_f64(),
        t_inputs.as_secs_f64(),
        t_walk.as_secs_f64()
    );
    let Some(old) = old else { return Ok(true) };
    let diff = plan::compare(&old, &new);
    let hooks_alike = old.hooks == new.hooks;
    if diff.is_empty() && hooks_alike {
        println!("discover: the same as {}", a.plan.as_deref().unwrap_or_else(|| "".as_ref()).display());
        return Ok(true);
    }
    print!("discover: differs from the plan (first: the plan's; second: this discovery's):\n{diff}");
    if !hooks_alike {
        println!("hooks differ: {} in the plan, {} here", old.hooks.len(), new.hooks.len());
    }
    Ok(!a.check)
}
