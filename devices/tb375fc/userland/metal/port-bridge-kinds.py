#!/usr/bin/env python3
"""Carry the message-kind table of Ken-u/MaliMetal@ed4d549 (nmb_message_kind, read by the frontend's msg rows)
onto an AdrenoMetal bridge NativeMetalObjects.rs.  usage: port-bridge-kinds.py <ken NativeMetalObjects.rs> <target>"""
import sys
from pathlib import Path

ken, target = Path(sys.argv[1]).read_text(), Path(sys.argv[2])
header = target.with_name("NativeMetalObjects.h")
h = header.read_text()
decl = "size_t nmb_message_kind(size_t index, uint64_t *count, char *out, size_t size);\n"
if decl not in h:
    anchor = "size_t nmb_last_warning(char *out, size_t size);\n"
    assert h.count(anchor) == 1
    header.write_text(h.replace(anchor, anchor + decl))
s = target.read_text()
# TB375FC: every non-zero WorkCounts field as "name value" lines (metal-cohere and other probes read it through the plugin).
wdecl = "size_t nmb_device_work_counts_text(const NmbDevice *, char *out, size_t size);\n"
if wdecl not in header.read_text():
    h = header.read_text()
    anchor = "bool nmb_device_texture_counts(const NmbDevice *, uint64_t out[8]);\n"
    assert h.count(anchor) == 1
    header.write_text(h.replace(anchor, anchor + wdecl))
if "fn nmb_device_work_counts_text" not in s:
    s += '''
/// TB375FC: the device's non-zero work counts, one "name value" line each, into the caller's `size` bytes (NUL-terminated, cut
/// at a line). The bytes written, without the NUL.
#[unsafe(no_mangle)]
pub extern "C" fn nmb_device_work_counts_text(device: *const NmbDevice, out: *mut std::ffi::c_char, size: usize) -> usize {
    guard(0, || {
        if out.is_null() || size == 0 {
            return Err("null text".into());
        }
        let w = get(device)?.0.work_counts();
        let text = format!("{w:?}");
        let body = text.trim_start_matches("WorkCounts {").trim_end_matches('}');
        let mut lines = String::new();
        for field in body.split(", ") {
            let mut it = field.trim().splitn(2, ": ");
            if let (Some(name), Some(value)) = (it.next(), it.next()) {
                if value != "0" && value != "false" {
                    lines.push_str(name);
                    lines.push(' ');
                    lines.push_str(value);
                    lines.push('\\n');
                }
            }
        }
        let mut n = lines.len().min(size - 1);
        while n > 0 && !lines.is_char_boundary(n) {
            n -= 1;
        }
        // SAFETY: the caller's `size` bytes.
        unsafe {
            std::ptr::copy_nonoverlapping(lines.as_ptr(), out.cast::<u8>(), n);
            *out.add(n) = 0;
        }
        Ok(n)
    })
}
'''
    target.write_text(s)
    print("work counts text carried")
if "fn nmb_message_kind" in s:
    sys.exit(0)
a = ken.index("// Every distinct message the sink hears")
b = ken.index("fn observe_message(message: &DebugMessage) {")
anchor = "fn observe_message(message: &DebugMessage) {\n"
assert s.count(anchor) == 1
s = s.replace(anchor, ken[a:b] + anchor + "    note_kind(message);\n")
target.write_text(s)
print("message kinds carried")
