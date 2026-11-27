//! Render builder diagnostics in the launcher's versioned event stream or on the terminal.
use crate::output::{Output, chosen};
use serde_json::{Map, Value, json};
use std::io::Write;
use tracing::field::{Field, Visit};
use tracing_subscriber::{Layer, filter::Targets, layer::Context, prelude::*};

pub fn init() {
    tracing_subscriber::registry()
        .with(Diagnostics.with_filter(Targets::new().with_target("longshot_builder", tracing::Level::INFO)))
        .init();
}

struct Diagnostics;

impl<S: tracing::Subscriber> Layer<S> for Diagnostics {
    fn on_event(&self, event: &tracing::Event<'_>, _: Context<'_, S>) {
        let mut fields = Fields(Map::new());
        event.record(&mut fields);
        let text = fields.0.remove("message").unwrap_or_default();
        if chosen() == Output::Json {
            let mut line = json!({
                "v": build_core::report::VERSION,
                "type": "log",
                "target": event.metadata().target(),
                "level": event.metadata().level().as_str(),
                "source": fields.0.remove("source").unwrap_or_else(|| json!("builder")),
                "text": text
            });
            for key in ["code", "stream"] {
                if let Some(value) = fields.0.remove(key) {
                    line[key] = value;
                }
            }
            line["fields"] = Value::Object(fields.0);
            let _ = writeln!(std::io::stdout().lock(), "{line}");
        } else if let Some(message) = text.as_str() {
            eprintln!("longshot: {message}");
        }
    }
}

struct Fields(Map<String, Value>);

impl Visit for Fields {
    fn record_str(&mut self, field: &Field, value: &str) {
        self.0.insert(field.name().into(), value.into());
    }
    fn record_u64(&mut self, field: &Field, value: u64) {
        self.0.insert(field.name().into(), value.into());
    }
    fn record_i64(&mut self, field: &Field, value: i64) {
        self.0.insert(field.name().into(), value.into());
    }
    fn record_bool(&mut self, field: &Field, value: bool) {
        self.0.insert(field.name().into(), value.into());
    }
    fn record_f64(&mut self, field: &Field, value: f64) {
        self.0.insert(field.name().into(), value.into());
    }
    fn record_debug(&mut self, field: &Field, value: &dyn std::fmt::Debug) {
        self.record_str(field, &format!("{value:?}"));
    }
}
