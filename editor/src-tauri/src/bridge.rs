#[cxx::bridge(namespace = "hazar_editor")]
pub(crate) mod ffi {
    unsafe extern "C++" {
        include!("bridge.hpp");

        fn run_document(source: &str) -> Result<String>;
    }
}
