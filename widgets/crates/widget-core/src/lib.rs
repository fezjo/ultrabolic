mod git;
mod model;
mod source;

pub use model::*;
pub use source::{DemoKind, Options, Provider};

use std::path::PathBuf;

pub fn run_cli() -> Option<Options> {
    let options = parse_args();
    if options.dump {
        let model = Provider::new(options.clone()).snapshot();
        match serde_json::to_string_pretty(&model) {
            Ok(text) => println!("{text}"),
            Err(error) => eprintln!("cannot serialize view model: {error}"),
        }
        return None;
    }
    Some(options)
}

fn parse_args() -> Options {
    let mut options = Options::from_env();
    let mut args = std::env::args().skip(1);
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--state" => options.state = args.next().map(PathBuf::from),
            "--pid" => {
                options.pid = args.next().and_then(|value| value.parse::<i32>().ok());
            }
            "--log" => options.log = args.next().map(PathBuf::from),
            "--cwd" => options.cwd = args.next().map(PathBuf::from),
            "--demo" => {
                options.demo = args.next().and_then(|value| DemoKind::parse(&value));
            }
            "--dump" => options.dump = true,
            "--help" | "-h" => {
                print_help();
                std::process::exit(0);
            }
            other => eprintln!("unknown argument: {other}"),
        }
    }
    options
}

impl Options {
    fn from_env() -> Self {
        let state = std::env::var_os("ULTRABOLIC_JOB_STATE").map(PathBuf::from);
        let pid = std::env::var("ULTRABOLIC_WIDGET_PID")
            .ok()
            .and_then(|value| value.parse::<i32>().ok());
        let log = std::env::var_os("ULTRABOLIC_WIDGET_LOG").map(PathBuf::from);
        let demo = std::env::var("ULTRABOLIC_WIDGET_DEMO")
            .ok()
            .and_then(|value| DemoKind::parse(&value));
        Self {
            state,
            pid,
            log,
            cwd: None,
            demo,
            dump: false,
        }
    }
}

fn print_help() {
    println!(
        "terminal widget\n\
         \n\
         Options:\n\
           --pid PID      terminal client PID (default: $ULTRABOLIC_WIDGET_PID)\n\
           --state PATH   job state JSON (default: $ULTRABOLIC_JOB_STATE)\n\
           --log PATH     file whose last lines are scanned for 83% / 120/163\n\
           --cwd PATH     fallback working directory when none is detected\n\
           --demo KIND    running | editor | ok | fail\n\
           --dump         print the data model as JSON and exit"
    );
}
