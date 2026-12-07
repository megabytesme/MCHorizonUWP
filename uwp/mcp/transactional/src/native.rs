//! Unintegrated native backend for the fixed, DataProtection-encrypted record.
//! Link the separately reviewed ProtectedTransaction.cpp; never substitute a
//! plaintext filesystem implementation if that backend is unavailable.
use super::{RecordStore, MAX_RECORD};
use std::{ffi::c_void, io};
use zeroize::Zeroizing;

extern "C" {
    fn horizon_auth_state_read(data: *mut *mut u8, length: *mut usize) -> i32;
    fn horizon_auth_state_replace(data: *const u8, length: usize) -> i32;
    fn horizon_auth_state_free(data: *mut c_void, length: usize);
}
#[derive(Clone, Copy)]
pub struct NativeRecordStore;
fn error() -> io::Error {
    io::Error::new(
        io::ErrorKind::Other,
        "protected authorization record unavailable",
    )
}
impl RecordStore for NativeRecordStore {
    fn read(&self) -> io::Result<Option<Zeroizing<Vec<u8>>>> {
        let mut output = std::ptr::null_mut();
        let mut length = 0;
        let status = unsafe { horizon_auth_state_read(&mut output, &mut length) };
        if status == 1 && output.is_null() && length == 0 {
            return Ok(None);
        }
        if status != 0 || output.is_null() || length == 0 || length > MAX_RECORD {
            if !output.is_null() {
                unsafe { horizon_auth_state_free(output.cast(), length) };
            }
            return Err(error());
        }
        let result = Zeroizing::new(unsafe { std::slice::from_raw_parts(output, length) }.to_vec());
        unsafe { horizon_auth_state_free(output.cast(), length) };
        Ok(Some(result))
    }
    fn replace(&mut self, data: &[u8]) -> io::Result<()> {
        if data.is_empty() || data.len() > MAX_RECORD {
            return Err(error());
        }
        if unsafe { horizon_auth_state_replace(data.as_ptr(), data.len()) } == 0 {
            Ok(())
        } else {
            Err(error())
        }
    }
}
