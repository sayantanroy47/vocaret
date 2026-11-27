//! Builds engine and session configs from (partial) JSON, as a host would from
//! its settings file, and prints what the library will be given.
//!
//!     cargo run --example serde_config            # uses the built-in JSON
//!     cargo run --example serde_config -- cfg.json
//!
//! Missing fields take their defaults, so a settings file only needs the
//! values it changes. Add `--open` to also create the engine and a session
//! against the core's fake backend.

use parlance::{Engine, EngineConfig, ModelConfig, SessionConfig};
use serde::Deserialize;

#[derive(Debug, Deserialize)]
#[serde(default, deny_unknown_fields)]
struct Settings {
    engine: EngineConfig,
    model: ModelConfig,
    session: SessionConfig,
}

impl Default for Settings {
    fn default() -> Self {
        Settings {
            engine: EngineConfig::default(),
            model: ModelConfig::new("base", "fake:"),
            session: SessionConfig::new("base"),
        }
    }
}

const BUILT_IN: &str = r#"{
    "engine": { "num_threads": 4, "max_parallel_decodes": 2, "gpu": "off", "log_level": "info" },
    "model": { "id": "base", "path": "fake:hello from the settings file" },
    "session": {
        "model_id": "base",
        "languages": ["en", "de"],
        "quality": "accurate",
        "overrun_policy": "drop_oldest",
        "cleanup": { "fillers": true, "repeats": true, "hygiene": true, "numbers": true },
        "endpoint_open_silence": { "millis": 1200 },
        "context": { "vocabulary": ["kubectl", "useState", "@reviewer"], "preceding_text": "Deploy with " }
    }
}"#;

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let open = args.iter().any(|a| a == "--open");
    let text = match args.iter().find(|a| !a.starts_with("--")) {
        Some(path) => std::fs::read_to_string(path)?,
        None => BUILT_IN.to_owned(),
    };
    let mut settings: Settings = serde_json::from_str(&text)?;
    let level = settings.engine.log_level;
    settings.engine = settings.engine.with_log(level, |level, line| eprintln!("[{level:?}] {line}"));

    println!("{settings:#?}");
    println!("session config as JSON:\n{}", serde_json::to_string_pretty(&settings.session)?);

    if open {
        let engine = Engine::new(settings.engine)?;
        let model = engine.load_model(&settings.model)?;
        let session = engine.open_session(&settings.session)?;
        println!("opened {session:?} on model {:?}: {:?}", model.id(), engine.model_info(&model)?);
    }
    Ok(())
}
