//! Legacy-administrator-only semantic XAML actions. No raw OS control.
use super::{GAME_NO_AI, GameCallSlot, control_enabled};
use horizon_uwp_mcp::protocol::{Fault, text_result};
use serde_json::{Value, json};
use std::sync::atomic::Ordering;

unsafe extern "C" {
    fn horizon_uwp_mcp_launcher_submit(
        command: u32,
        arg: *const u8,
        len: usize,
        timeout_ms: u32,
    ) -> u64;
    fn horizon_uwp_mcp_launcher_poll(
        id: u64,
        out: *mut u8,
        capacity: usize,
        written: *mut usize,
    ) -> i32;
    fn horizon_uwp_mcp_launcher_cancel(id: u64) -> i32;
}

pub(super) fn is_tool(name: &str) -> bool {
    matches!(name, "uwp_launcher_snapshot" | "uwp_launcher_action")
}

pub(super) fn list() -> Vec<Value> {
    vec![
        json!({"name":"uwp_launcher_snapshot","description":"Read the current launcher and account-dialog state.","inputSchema":{"type":"object","properties":{},"additionalProperties":false}}),
        json!({"name":"uwp_launcher_action","description":"Submit one semantic launcher action and await its UI-thread result. A submitted Play or account choice requires a later state check.","inputSchema":{"type":"object","properties":{"action":{"type":"string","enum":["navigate","renderer","play","accounts","account_choice","offline_option","select_account","offline_name","first_run","launch_world","launch_saved_server","direct_server","destinations"]},"value":{"type":"string","maxLength":128}},"required":["action"],"additionalProperties":false}}),
    ]
}

/// Validated, owned launcher action payload. Legacy dispatch uses this parser;
/// scoped OAuth dispatch can reuse it for the same command and argument bounds.
#[derive(Debug, Eq, PartialEq)]
pub(super) struct ParsedAction {
    pub command: u32,
    pub argument: String,
}
impl ParsedAction {
    pub(super) fn is_scoped_play_candidate(&self) -> bool {
        self.command == 4 && self.argument.is_empty()
    }
    /// Renderer selection is a synchronous LocalSettings/atomic update when
    /// the launcher is not displaying Settings. Native repeats this guard.
    pub(super) fn is_scoped_sync_candidate(&self) -> bool {
        self.command == 3 && matches!(self.argument.as_str(), "0" | "1" | "2" | "3")
    }
}

pub(super) fn scoped_renderer_action_tool() -> Value {
    json!({"name":"uwp_launcher_action","description":"Select a renderer that passed its device probe. The current XAML screen must be outside Settings.","inputSchema":{"type":"object","properties":{"action":{"type":"string","enum":["renderer"]},"value":{"type":"string","enum":["0","1","2","3"]}},"required":["action","value"],"additionalProperties":false}})
}

pub(super) fn scoped_action_tool(play_enabled: bool) -> Value {
    let mut tool = scoped_renderer_action_tool();
    if play_enabled {
        let renderer = tool["inputSchema"].clone();
        tool["description"] = "Select a probed renderer, or submit the current launcher Play choice. Play submission does not confirm engine startup.".into();
        tool["inputSchema"] = json!({
            "type":"object",
            "oneOf":[renderer,{
                "type":"object",
                "properties":{"action":{"type":"string","enum":["play"]},"value":{"type":"string","enum":[""]}},
                "required":["action"],"additionalProperties":false
            }]
        });
    }
    tool
}

pub(super) fn parse_action(args: &Value) -> Result<ParsedAction, Fault> {
    let invalid = || Fault::new(400, -32602, "Invalid launcher arguments");
    let object = args.as_object().ok_or_else(invalid)?;
    if object.keys().any(|key| key != "action" && key != "value") {
        return Err(invalid());
    }
    let action = object
        .get("action")
        .and_then(Value::as_str)
        .ok_or_else(invalid)?;
    let value = match object.get("value") {
        None => "",
        Some(value) => value.as_str().ok_or_else(invalid)?,
    };
    if value.len() > 128 || value.chars().any(char::is_control) {
        return Err(invalid());
    }
    let command = match action {
        "navigate" if ["home", "settings", "servers", "saves"].contains(&value) => 2,
        "renderer" if ["0", "1", "2", "3"].contains(&value) => 3,
        "play" if value.is_empty() => 4,
        "accounts" if value.is_empty() => 5,
        "account_choice" if ["add", "choose"].contains(&value) => 6,
        "offline_option" if value.is_empty() => 7,
        "select_account"
            if !value.is_empty()
                && value.len() <= 2
                && value.bytes().all(|byte| byte.is_ascii_digit()) =>
        {
            8
        }
        "offline_name"
            if (3..=16).contains(&value.len())
                && value
                    .bytes()
                    .all(|byte| byte.is_ascii_alphanumeric() || byte == b'_') =>
        {
            9
        }
        "first_run" if ["continue", "not_now"].contains(&value) => 10,
        "launch_world" if !value.is_empty() => 11,
        "launch_saved_server" if !value.is_empty() => 12,
        "direct_server" if !value.is_empty() => 13,
        "destinations" if value.is_empty() => 14,
        _ => return Err(invalid()),
    };
    Ok(ParsedAction {
        command,
        argument: value.to_owned(),
    })
}

pub(super) fn call(name: &str, args: &Value) -> Result<Value, Fault> {
    let invalid = || Fault::new(400, -32602, "Invalid launcher arguments");
    let object = args.as_object().ok_or_else(invalid)?;
    let (command, argument) = if name == "uwp_launcher_snapshot" {
        if !object.is_empty() {
            return Err(invalid());
        }
        (1, String::new())
    } else if name == "uwp_launcher_action" {
        let parsed = parse_action(args)?;
        (parsed.command, parsed.argument)
    } else {
        return Err(invalid());
    };
    let Some(_slot) = GameCallSlot::acquire() else {
        return Ok(text_result("Launcher control is busy.", true));
    };
    if !control_enabled() || GAME_NO_AI.load(Ordering::Acquire) {
        return Ok(text_result("Launcher control is unavailable.", true));
    }
    let id = unsafe {
        horizon_uwp_mcp_launcher_submit(command, argument.as_ptr(), argument.len(), 8000)
    };
    if id == 0 {
        return Ok(text_result("Launcher action was not admitted.", true));
    }
    let deadline = std::time::Instant::now() + std::time::Duration::from_secs(8);
    loop {
        let mut buffer = vec![0; 16 * 1024];
        let mut written = 0usize;
        let result = unsafe {
            horizon_uwp_mcp_launcher_poll(id, buffer.as_mut_ptr(), buffer.len(), &mut written)
        };
        match result {
            1 if written <= buffer.len() => {
                let value: Value = serde_json::from_slice(&buffer[..written])
                    .map_err(|_| Fault::new(500, -32603, "Invalid launcher response"))?;
                let error = value["status"].as_str() != Some("completed");
                return Ok(text_result(&value.to_string(), error));
            }
            0 | 2 => {}
            -3 => {
                return Ok(text_result(
                    "Launcher action expired or was cancelled before execution.",
                    true,
                ));
            }
            _ => return Ok(text_result("Launcher action result is unavailable.", true)),
        }
        if !control_enabled()
            || GAME_NO_AI.load(Ordering::Acquire)
            || std::time::Instant::now() >= deadline
        {
            let cancelled = unsafe { horizon_uwp_mcp_launcher_cancel(id) };
            return Ok(text_result(
                if cancelled == 0 {
                    "Launcher action cancelled before execution."
                } else {
                    "Launcher action may be executing or completed; its result is unconfirmed."
                },
                true,
            ));
        }
        std::thread::sleep(std::time::Duration::from_millis(25));
    }
}

#[cfg(test)]
mod tests {
    use super::{ParsedAction, parse_action, scoped_action_tool, scoped_renderer_action_tool};
    use serde_json::{Value, json};

    fn parsed(command: u32, argument: &str) -> ParsedAction {
        ParsedAction {
            command,
            argument: argument.to_owned(),
        }
    }

    #[test]
    fn action_parser_preserves_native_command_mapping() {
        let cases = [
            (
                json!({"action":"navigate","value":"settings"}),
                2,
                "settings",
            ),
            (json!({"action":"renderer","value":"3"}), 3, "3"),
            (json!({"action":"play"}), 4, ""),
            (json!({"action":"accounts"}), 5, ""),
            (
                json!({"action":"account_choice","value":"choose"}),
                6,
                "choose",
            ),
            (json!({"action":"offline_option"}), 7, ""),
            (json!({"action":"select_account","value":"12"}), 8, "12"),
            (
                json!({"action":"offline_name","value":"Player_1"}),
                9,
                "Player_1",
            ),
            (
                json!({"action":"first_run","value":"not_now"}),
                10,
                "not_now",
            ),
            (
                json!({"action":"launch_world","value":"World A"}),
                11,
                "World A",
            ),
            (
                json!({"action":"launch_saved_server","value":"server.example:25565"}),
                12,
                "server.example:25565",
            ),
            (
                json!({"action":"direct_server","value":"server.example"}),
                13,
                "server.example",
            ),
            (json!({"action":"destinations"}), 14, ""),
        ];
        for (input, command, argument) in cases {
            let action = parse_action(&input).unwrap_or_else(|_| panic!("valid mapped action"));
            assert_eq!(action, parsed(command, argument));
            assert_eq!(action.is_scoped_sync_candidate(), command == 3);
            assert_eq!(action.is_scoped_play_candidate(), command == 4);
        }
    }

    #[test]
    fn scoped_launcher_schema_exposes_only_renderer_selection() {
        let schema = scoped_renderer_action_tool();
        assert_eq!(schema["name"], "uwp_launcher_action");
        assert_eq!(
            schema["inputSchema"]["properties"]["action"]["enum"],
            json!(["renderer"])
        );
        assert_eq!(
            schema["inputSchema"]["properties"]["value"]["enum"],
            json!(["0", "1", "2", "3"])
        );
        assert_eq!(
            schema["inputSchema"]["required"],
            json!(["action", "value"])
        );
        assert_eq!(scoped_action_tool(false), schema);
    }

    #[test]
    fn scoped_play_schema_is_explicit_and_does_not_include_accounts_or_destinations() {
        let tool = scoped_action_tool(true);
        let alternatives = tool["inputSchema"]["oneOf"].as_array().unwrap();
        assert_eq!(alternatives.len(), 2);
        assert_eq!(alternatives[0], scoped_renderer_action_tool()["inputSchema"]);
        assert_eq!(alternatives[1]["properties"]["action"]["enum"], json!(["play"]));
        assert_eq!(alternatives[1]["properties"]["value"]["enum"], json!([""]));
        assert_eq!(alternatives[1]["additionalProperties"], false);
    }

    #[test]
    fn action_parser_rejects_invalid_shapes_types_and_controls() {
        for input in [
            Value::Null,
            json!([]),
            json!({}),
            json!({"action":4}),
            json!({"action":"play","value":false}),
            json!({"action":"play","extra":"field"}),
            json!({"action":"play","value":"\n"}),
            json!({"action":"play","value":"x".repeat(129)}),
            json!({"action":"unknown"}),
        ] {
            assert_eq!(parse_action(&input).unwrap_err().status, 400, "{input}");
        }
    }

    #[test]
    fn action_parser_enforces_action_specific_values() {
        for input in [
            json!({"action":"navigate","value":"about"}),
            json!({"action":"renderer","value":"4"}),
            json!({"action":"play","value":"yes"}),
            json!({"action":"account_choice","value":"delete"}),
            json!({"action":"select_account","value":"123"}),
            json!({"action":"select_account","value":"-1"}),
            json!({"action":"offline_name","value":"ab"}),
            json!({"action":"offline_name","value":"name with space"}),
            json!({"action":"first_run","value":"skip"}),
            json!({"action":"destinations","value":"all"}),
        ] {
            assert_eq!(parse_action(&input).unwrap_err().status, 400, "{input}");
        }
        assert!(parse_action(&json!({"action":"launch_world","value":"x".repeat(128)})).is_ok());
        assert_eq!(
            parse_action(&json!({"action":"launch_world","value":"x".repeat(129)}))
                .unwrap_err()
                .status,
            400
        );
        let at_byte_limit = "é".repeat(64);
        let parsed = parse_action(&json!({"action":"launch_world","value":at_byte_limit}))
            .unwrap_or_else(|_| panic!("valid byte-limited world"));
        assert_eq!(parsed.argument.len(), 128);
        assert!(parse_action(&json!({"action":"launch_world","value":"é".repeat(65)})).is_err());
        assert!(parse_action(&json!({"action":"launch_world","value":"\u{0085}"})).is_err());
    }
}
