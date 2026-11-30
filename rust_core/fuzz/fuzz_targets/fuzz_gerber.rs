#![no_main]

use libfuzzer_sys::fuzz_target;
use readkicad_core::core::gerber::GerberParser;

fuzz_target!(|data: &[u8]| {
    let text = String::from_utf8_lossy(data);
    let mut parser = GerberParser::new();
    let _ = parser.parse_checked_with_warnings(&text);
});
