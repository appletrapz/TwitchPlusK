#!/usr/bin/env python3
"""Test the production native VAFT continuity algorithm with synthetic HLS windows."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / "Sources/Adblock/Vaft/TwitchAdBlock.c").read_text()

def extract(name):
    match = re.search(r"^static [^\n]*\b" + name + r"\(", source, re.M)
    while match and source[match.start():source.index("\n", match.start())].endswith(";"):
        start = source.index("\n", match.start()) + 1
        next_match = re.search(r"^static [^\n]*\b" + name + r"\(", source[start:], re.M)
        if not next_match:
            raise RuntimeError(name)
        return source[start + next_match.start():source.index("\n}", start + next_match.start()) + 2]
    if not match:
        raise RuntimeError(name)
    return source[match.start():source.index("\n}", match.start()) + 2]

prefix = r'''
#define _GNU_SOURCE
#define _DARWIN_C_SOURCE
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <assert.h>
#include <time.h>
#include <math.h>
#define TAS_MANIFEST_CAPACITY 262144
typedef struct TASContinuity TASContinuity;
static void tas_diag_log(const char *event, const char *detail) {
    (void)event; (void)detail;
}
'''
structs = source[source.index("#define TAS_CONTINUITY_SEGMENTS"):source.index("static void continuity_playlist_clear(")]
helpers = ("starts_with", "contains", "replace_owned_string", "append_text", "trim_manifest_line")
continuity = ("continuity_playlist_clear", "continuity_free", "continuity_date", "continuity_parse",
              "continuity_render", "continuity_drop_first", "continuity_update")
harness = r'''
#define HEAD "#EXTM3U\n#EXT-X-VERSION:6\n#EXT-X-TARGETDURATION:2\n"
#define START "#EXT-X-PROGRAM-DATE-TIME:2026-12-18T10:00:00Z\n"
#define A "#EXTINF:2,live\nhttps://cdn.test/a.m4s\n"
#define B "#EXTINF:2,live\nhttps://cdn.test/b.m4s\n"
#define C "#EXTINF:2,live\nhttps://cdn.test/c.m4s\n"
int main(void) {
    TASContinuityPlaylist parsed;
    assert(!continuity_parse(HEAD START A, &parsed));
    assert(!continuity_parse(HEAD "#EXT-X-MEDIA-SEQUENCE:invalid\n" START A, &parsed));
    assert(!continuity_parse(HEAD "#EXT-X-MEDIA-SEQUENCE:10\n#EXT-X-MEDIA-SEQUENCE:11\n" START A, &parsed));
    assert(!continuity_parse(HEAD "#EXT-X-MEDIA-SEQUENCE:18446744073709551616\n" START A, &parsed));
    TASContinuity *state = calloc(1, sizeof(*state));
    assert(state);
    char *out = continuity_update(state, HEAD "#EXT-X-MEDIA-SEQUENCE:10\n" START A B, 1);
    assert(out && state->output.count == 2 && state->output.sequence == 10);
    free(out);
    out = continuity_update(state, HEAD "#EXT-X-MEDIA-SEQUENCE:10\n" START A, 1);
    assert(out && strstr(out, "/b.m4s") && state->output.count == 2);
    free(out);
    out = continuity_update(state, HEAD "#EXT-X-MEDIA-SEQUENCE:9\n" START A B, 1);
    assert(out && state->output.sequence == 10);
    free(out);
    out = continuity_update(state, HEAD "#EXT-X-MEDIA-SEQUENCE:11\n#EXT-X-PROGRAM-DATE-TIME:2026-12-18T10:00:02Z\n" B C, 1);
    assert(out && state->output.sequence == 11 && strstr(out, "/c.m4s"));
    free(out);
    continuity_free(state);
    puts("VAFT continuity regression checks passed");
}
'''
with tempfile.TemporaryDirectory() as folder:
    path = Path(folder)
    (path / "test.c").write_text(prefix + "\n\n".join(map(extract, helpers)) + "\n" +
                                 structs + "\n\n".join(map(extract, continuity)) + "\n" + harness)
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                    str(path / "test.c"), "-lm", "-o", str(path / "test")], check=True)
    subprocess.run([str(path / "test")], check=True)
