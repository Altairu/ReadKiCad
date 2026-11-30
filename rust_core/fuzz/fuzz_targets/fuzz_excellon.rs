#![no_main]

use libfuzzer_sys::fuzz_target;
use readkicad_core::core::excellon::ExcellonParser;

fuzz_target!(|data: &[u8]| {
    let text = String::from_utf8_lossy(data);
    let mut parser = ExcellonParser::new();
    let _ = parser.parse_checked(&text);
});
