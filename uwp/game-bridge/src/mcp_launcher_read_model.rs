//! Unregistered pure launcher read model. No native/file access or authority.
//!
//! A future trusted worker must resolve the actual launch resources, verify
//! their preparation, and supply every row under one revision. This model does
//! not prove those inputs or authorize dispatch. There is deliberately no
//! production provider, module wiring, tool registration, or settings fallback.
use serde_json::{Value, json};

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(crate) enum ResourceState {
    Ready,
    Missing,
    Corrupt,
    Incompatible,
    Unknown,
}

pub(crate) struct Identity {
    pub client_tag: String,
    pub minecraft: String,
}

pub(crate) struct Installation {
    // A registered opaque installation ID, never a profile, world or path.
    pub id: String,
    pub resources: ResourceState,
}

#[derive(Debug, Eq, PartialEq)]
pub(crate) enum ReadError {
    InvalidArguments,
    Unavailable,
    Unsupported,
}

pub(crate) struct Snapshot {
    revision: u64,
    identity: Identity,
    selected: String,
    installations: Vec<Installation>,
}

fn identifier(value: &str, limit: usize, version: bool) -> bool {
    !value.is_empty()
        && value.len() <= limit
        && value.bytes().all(|byte| {
            byte.is_ascii_alphanumeric()
                || matches!(byte, b'-' | b'_')
                || (version && matches!(byte, b'.' | b'+'))
        })
}

impl Snapshot {
    pub(crate) fn new(
        revision: u64,
        identity: Identity,
        selected: String,
        installations: Vec<Installation>,
    ) -> Result<Self, ReadError> {
        if revision == 0
            || !identifier(&identity.client_tag, 128, true)
            || !identifier(&identity.minecraft, 128, true)
            || installations.is_empty()
            || installations.len() > 16
            || !identifier(&selected, 64, false)
        {
            return Err(ReadError::Unavailable);
        }
        for (index, row) in installations.iter().enumerate() {
            if !identifier(&row.id, 64, false)
                || row.resources == ResourceState::Unknown
                || installations[..index]
                    .iter()
                    .any(|other| other.id.eq_ignore_ascii_case(&row.id))
            {
                return Err(ReadError::Unavailable);
            }
        }
        if !installations.iter().any(|row| row.id == selected) {
            return Err(ReadError::Unavailable);
        }
        Ok(Self {
            revision,
            identity,
            selected,
            installations,
        })
    }

    /// Canonical response body, without an MCP envelope. The caller must still
    /// perform real grant/session/NoAI checks and hold the preparation read
    /// lease through capture, revision recheck and response ownership.
    pub(crate) fn read(
        &self,
        name: &str,
        args: &Value,
        current_revision: u64,
    ) -> Result<Value, ReadError> {
        if current_revision != self.revision {
            return Err(ReadError::Unavailable);
        }
        let args = args.as_object().ok_or(ReadError::InvalidArguments)?;
        match name {
            "versions" => {
                if args.keys().any(|key| key != "installed") {
                    return Err(ReadError::InvalidArguments);
                }
                // Match Night's installed-client subset. No release discovery,
                // downloads or invented availability for installed=false.
                if args.get("installed").is_some_and(|value| value != true) {
                    return Err(ReadError::Unsupported);
                }
                let selected = self
                    .installations
                    .iter()
                    .find(|row| row.id == self.selected)
                    .ok_or(ReadError::Unavailable)?;
                Ok(json!([{
                    "tag":self.identity.client_tag, "installed":true,
                    "prepared":selected.resources == ResourceState::Ready,
                    "minecraft":self.identity.minecraft, "selected":true
                }]))
            }
            "instance_list" => {
                if !args.is_empty() {
                    return Err(ReadError::InvalidArguments);
                }
                Ok(Value::Array(
                    self.installations
                        .iter()
                        .map(|row| {
                            json!({
                                "id":row.id, "name":row.id, "selected":row.id == self.selected,
                                "prepared":row.resources == ResourceState::Ready
                            })
                        })
                        .collect(),
                ))
            }
            // Do not present package identity alone as complete settings, or
            // fabricate independent Wii U controller/touch preferences.
            _ => Err(ReadError::Unsupported),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn identity() -> Identity {
        Identity {
            client_tag: "1.2.3-client+4".into(),
            minecraft: "26.3-snapshot-1".into(),
        }
    }
    fn row(id: &str, resources: ResourceState) -> Installation {
        Installation {
            id: id.into(),
            resources,
        }
    }
    fn snapshot(rows: Vec<Installation>) -> Result<Snapshot, ReadError> {
        Snapshot::new(7, identity(), "default".into(), rows)
    }

    #[test]
    fn complete_snapshot_projects_exact_canonical_shapes_without_paths_or_profiles() {
        let model = snapshot(vec![
            row("default", ResourceState::Ready),
            row("secondary", ResourceState::Missing),
        ])
        .unwrap();
        assert_eq!(
            model.read("versions", &json!({}), 7).unwrap(),
            json!([{
                "tag":"1.2.3-client+4", "installed":true, "prepared":true,
                "minecraft":"26.3-snapshot-1", "selected":true
            }])
        );
        assert_eq!(
            model.read("instance_list", &json!({}), 7).unwrap(),
            json!([
                {"id":"default","name":"default","selected":true,"prepared":true},
                {"id":"secondary","name":"secondary","selected":false,"prepared":false}
            ])
        );
        assert_eq!(
            model.read("versions", &json!({"installed":true}), 7),
            model.read("versions", &json!({}), 7)
        );
    }

    #[test]
    fn unknown_or_incomplete_snapshot_is_unavailable_instead_of_false_or_empty() {
        for rows in [
            vec![],
            vec![row("other", ResourceState::Ready)],
            vec![row("default", ResourceState::Unknown)],
            vec![
                row("default", ResourceState::Ready),
                row("other", ResourceState::Unknown),
            ],
        ] {
            assert!(matches!(snapshot(rows), Err(ReadError::Unavailable)));
        }
        assert!(
            Snapshot::new(
                0,
                identity(),
                "default".into(),
                vec![row("default", ResourceState::Ready)]
            )
            .is_err()
        );
        for state in [
            ResourceState::Missing,
            ResourceState::Corrupt,
            ResourceState::Incompatible,
        ] {
            let model = snapshot(vec![row("default", state)]).unwrap();
            assert_eq!(
                model.read("versions", &json!({}), 7).unwrap()[0]["prepared"],
                false
            );
            assert_eq!(
                model.read("instance_list", &json!({}), 7).unwrap()[0]["prepared"],
                false
            );
        }
    }

    #[test]
    fn bounded_ids_and_identity_reject_paths_control_text_and_windows_aliases() {
        for id in [
            "",
            "../private",
            "C:\\private",
            "name with spaces",
            "profile@example",
            "new\nline",
        ] {
            assert!(
                snapshot(vec![
                    row("default", ResourceState::Ready),
                    row(id, ResourceState::Ready)
                ])
                .is_err()
            );
        }
        assert!(
            snapshot(vec![
                row("default", ResourceState::Ready),
                row("DEFAULT", ResourceState::Ready)
            ])
            .is_err()
        );
        let mut bounded = vec![row("default", ResourceState::Ready)];
        bounded.extend((1..16).map(|i| row(&format!("installation_{i}"), ResourceState::Ready)));
        assert!(snapshot(bounded).is_ok());
        let mut excessive = vec![row("default", ResourceState::Ready)];
        excessive.extend((1..17).map(|i| row(&format!("installation_{i}"), ResourceState::Ready)));
        assert!(snapshot(excessive).is_err());
        let mut invalid = identity();
        invalid.client_tag = "not recorded".into();
        assert!(
            Snapshot::new(
                7,
                invalid,
                "default".into(),
                vec![row("default", ResourceState::Ready)]
            )
            .is_err()
        );
    }

    #[test]
    fn reads_deny_stale_revision_unsupported_settings_and_mutation_arguments() {
        let model = snapshot(vec![row("default", ResourceState::Ready)]).unwrap();
        for revision in [0, 6, 8] {
            assert_eq!(
                model.read("versions", &json!({}), revision),
                Err(ReadError::Unavailable)
            );
        }
        for value in [json!(false), Value::Null, json!("true"), json!(1)] {
            assert_eq!(
                model.read("versions", &json!({"installed":value}), 7),
                Err(ReadError::Unsupported)
            );
        }
        for (name, args) in [
            ("versions", json!({"proxy":"private"})),
            ("instance_list", json!({"instance":"default"})),
            ("versions", Value::Null),
        ] {
            assert_eq!(model.read(name, &args, 7), Err(ReadError::InvalidArguments));
        }
        for args in [json!({}), json!({"key":"selected-version","value":"other"})] {
            assert_eq!(
                model.read("settings", &args, 7),
                Err(ReadError::Unsupported)
            );
        }
    }
}
