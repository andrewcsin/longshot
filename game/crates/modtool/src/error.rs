//! A command's failure, and the exit status it has.

use std::process::ExitCode;

/// Why a command stopped.
#[derive(Debug, thiserror::Error)]
pub enum Error {
    /// A command line it does not take (exit 2).
    #[error("{0}")]
    Usage(String),
    /// The command ran and found something wrong, or could not do its work (exit 1).
    #[error("{0}")]
    Failed(String),
    /// A tool it needs is not installed (exit 77: `check --types` without `tsgo`).
    #[error("{0}")]
    Missing(String),
    /// A mod operation's failure, with its code (mod-ops.md's: `refused`, `not_found`, `hash_mismatch`...).
    #[error(transparent)]
    Op(#[from] crate::ops::OpError),
    /// A file it needs could not be read or written.
    #[error("{path}: {source}")]
    Io {
        /// The file or folder.
        path: String,
        /// The system's error.
        source: std::io::Error,
    },
}

impl Error {
    /// An I/O error on `path`.
    pub fn io(path: impl AsRef<std::path::Path>, source: std::io::Error) -> Self {
        Self::Io { path: path.as_ref().display().to_string(), source }
    }

    /// The short code a launcher reads (`--output json`'s `error.code`).
    #[must_use]
    pub fn code(&self) -> &str {
        match self {
            Self::Usage(_) => "usage",
            Self::Failed(_) => "failed",
            Self::Missing(_) => "missing",
            Self::Io { .. } => "io",
            Self::Op(e) => e.code.as_str(),
        }
    }

    /// The exit status.
    #[must_use]
    pub fn exit_code(&self) -> ExitCode {
        ExitCode::from(match self {
            Self::Usage(_) => 2,
            Self::Missing(_) => 77,
            Self::Op(e) if e.code == "bad_args" => 2,
            Self::Failed(_) | Self::Io { .. } | Self::Op(_) => 1,
        })
    }
}

/// A command's result.
pub type Result<T, E = Error> = std::result::Result<T, E>;
