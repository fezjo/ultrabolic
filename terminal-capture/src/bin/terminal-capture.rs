use std::process::ExitCode;

const BASH: &str = include_str!("../../shell-integration/osc133.bash");
const ZSH: &str = include_str!("../../shell-integration/osc133.zsh");

fn main() -> ExitCode {
    let mut arguments = std::env::args().skip(1);
    let Some(argument) = arguments.next() else {
        help();
        return ExitCode::from(2);
    };
    match argument.as_str() {
        "--print-osc133" => {
            let Some(shell) = arguments.next() else {
                eprintln!("terminal-capture: --print-osc133 needs a shell name");
                return ExitCode::from(2);
            };
            let script = match shell.as_str() {
                "bash" => BASH,
                "zsh" => ZSH,
                _ => {
                    eprintln!("terminal-capture: unknown shell: {shell}");
                    return ExitCode::from(2);
                }
            };
            print!("{script}");
            ExitCode::SUCCESS
        }
        "-h" | "--help" => {
            help();
            ExitCode::SUCCESS
        }
        other => {
            eprintln!("terminal-capture: unknown argument: {other}");
            help();
            ExitCode::from(2)
        }
    }
}

fn help() {
    eprintln!(
        "terminal-capture: print the shell integration snippet

Usage:
  terminal-capture --print-osc133 <bash|zsh>

Print the OSC 133 snippet for the given shell. Source it from the shell's
interactive startup file."
    );
}
