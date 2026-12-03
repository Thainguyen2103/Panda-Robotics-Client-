"""Use PSRAM for the Gemini Live responses that exceed the library's 15 KiB limit."""

from pathlib import Path

Import("env")

dependencies = Path(env.subst("$PROJECT_LIBDEPS_DIR")) / env.subst("$PIOENV")
source = dependencies / "WebSockets" / "src" / "WebSockets.cpp"
original = source.read_text(encoding="utf-8")
patched = original
replacements = {
    "if(header->payloadLen > WEBSOCKETS_MAX_DATA_SIZE)":
        "if(header->payloadLen > (96 * 1024))",
    "payload = (uint8_t *)malloc(header->payloadLen + 1);":
        "payload = (uint8_t *)ps_malloc(header->payloadLen + 1);",
    "(length < 1400)) && (GET_FREE_HEAP > 6000)":
        "(length < 6000)) && (GET_FREE_HEAP > 12000)",
}
for before, after in replacements.items():
    if after not in patched:
        if patched.count(before) != 1:
            raise RuntimeError("WebSockets changed. Review the Gemini Live PSRAM patch.")
        patched = patched.replace(before, after)
if patched != original:
    source.write_text(patched, encoding="utf-8")
