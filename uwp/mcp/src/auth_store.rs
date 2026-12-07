//! OAuth records in the existing protected credential store, separate from the
//! legacy Ben-Desktop bearer. No plaintext or session-only fallback is allowed.
use crate::{oauth::Persistence, SecretStore};
use std::io;
use zeroize::Zeroizing;

const KEY: &str = "mcp.oauth.trust.v1";
const LIMIT: usize = 64 * 1024;

pub struct ProtectedPersistence<S> {
    store: S,
}

impl<S> ProtectedPersistence<S> {
    pub fn new(store: S) -> Self {
        Self { store }
    }
}

fn storage_error() -> io::Error {
    io::Error::new(io::ErrorKind::Other, "protected OAuth storage unavailable")
}

impl<S: SecretStore> Persistence for ProtectedPersistence<S> {
    fn load(&self) -> io::Result<Option<Zeroizing<Vec<u8>>>> {
        let value = self.store.get(KEY).map_err(|_| storage_error())?;
        value
            .map(|value| {
                let value = Zeroizing::new(value);
                if value.is_empty() || value.len() > LIMIT {
                    return Err(storage_error());
                }
                Ok(Zeroizing::new(value.as_bytes().to_vec()))
            })
            .transpose()
    }

    fn save(&mut self, data: &[u8]) -> io::Result<()> {
        if data.is_empty() || data.len() > LIMIT {
            return Err(storage_error());
        }
        let value = std::str::from_utf8(data).map_err(|_| storage_error())?;
        self.store.set(KEY, value).map_err(|_| storage_error())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{
        cell::{Cell, RefCell},
        collections::BTreeMap,
        rc::Rc,
    };

    #[derive(Clone, Default)]
    struct Store {
        values: Rc<RefCell<BTreeMap<String, String>>>,
        fail: Rc<Cell<bool>>,
    }
    impl SecretStore for Store {
        type Error = ();
        fn get(&self, key: &str) -> Result<Option<String>, ()> {
            if self.fail.get() {
                return Err(());
            }
            Ok(self.values.borrow().get(key).cloned())
        }
        fn set(&self, key: &str, value: &str) -> Result<(), ()> {
            if self.fail.get() {
                return Err(());
            }
            self.values.borrow_mut().insert(key.into(), value.into());
            Ok(())
        }
        fn remove(&self, key: &str) -> Result<(), ()> {
            self.values.borrow_mut().remove(key);
            Ok(())
        }
    }

    #[test]
    fn oauth_store_preserves_legacy_bearer_and_propagates_failures() {
        let store = Store::default();
        let token = crate::Token::parse(&"a".repeat(64)).unwrap();
        crate::provision(&store, &token).unwrap();
        let mut protected = ProtectedPersistence::new(store.clone());
        assert!(protected.load().unwrap().is_none());
        protected.save(b"{\"version\":1}").unwrap();
        let reopened = ProtectedPersistence::new(store.clone());
        assert_eq!(
            reopened.load().unwrap().unwrap().as_slice(),
            b"{\"version\":1}"
        );
        assert_eq!(
            store.values.borrow().get(crate::KEY).unwrap(),
            token.expose()
        );
        store.fail.set(true);
        assert!(protected.load().is_err());
        assert!(protected.save(b"{}").is_err());
        store.fail.set(false);
        for bytes in [Vec::new(), vec![0xff], vec![b'a'; LIMIT + 1]] {
            assert!(protected.save(&bytes).is_err());
        }
        assert_eq!(
            reopened.load().unwrap().unwrap().as_slice(),
            b"{\"version\":1}"
        );
    }
}
