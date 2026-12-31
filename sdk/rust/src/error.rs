use std::fmt;

/// Errors returned by the Vork Rust SDK.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum VorkError {
    /// Missing or invalid Bearer authentication (HTTP 401).
    Auth(String),
    /// Missing table or key (HTTP 404).
    NotFound(String),
    /// Any other HTTP or vork-http error response.
    Http {
        status: u16,
        message: String,
        detail: Option<String>,
    },
    /// Protocol or JSON decoding failure.
    Protocol(String),
    /// Socket/IO failure while talking to vork-http.
    Io(String),
    /// Invalid argument or unsupported configuration.
    InvalidArgument(String),
}

impl VorkError {
    /// HTTP status code associated with this error, if any.
    pub fn status_code(&self) -> Option<u16> {
        match self {
            VorkError::Auth(_) => Some(401),
            VorkError::NotFound(_) => Some(404),
            VorkError::Http { status, .. } => Some(*status),
            _ => None,
        }
    }

    pub fn is_auth(&self) -> bool {
        matches!(self, VorkError::Auth(_))
    }

    pub fn is_not_found(&self) -> bool {
        matches!(self, VorkError::NotFound(_))
    }

    pub fn message(&self) -> String {
        self.to_string()
    }
}

impl fmt::Display for VorkError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            VorkError::Auth(message) => write!(f, "Unauthorized: {message}"),
            VorkError::NotFound(message) => write!(f, "Not found: {message}"),
            VorkError::Http {
                status,
                message,
                detail,
            } => {
                if let Some(detail) = detail {
                    write!(f, "HTTP error {status}: {message}: {detail}")
                } else {
                    write!(f, "HTTP error {status}: {message}")
                }
            }
            VorkError::Protocol(message) => write!(f, "Protocol error: {message}"),
            VorkError::Io(message) => write!(f, "Connection error: {message}"),
            VorkError::InvalidArgument(message) => write!(f, "Invalid argument: {message}"),
        }
    }
}

impl std::error::Error for VorkError {}
