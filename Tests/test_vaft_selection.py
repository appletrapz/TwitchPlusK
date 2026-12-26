#!/usr/bin/env python3
"""Compile production VAFT parsing/selection functions with local fixture playlists."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / "Sources/Adblock/Vaft/TwitchAdBlock.c").read_text()
names = ("starts_with", "contains", "parse_attribute", "trim_manifest_line",
         "variant_resolution_area", "variant_is_audio_only", "variant_codec_family",
         "variant_for_resolution", "has_ad_markers")

def extract(name):
    match = re.search(r"^static [^\n]*\b" + name + r"\(", source, re.M)
    if not match:
        raise RuntimeError("Missing production function: " + name)
    return source[match.start():source.index("\n}", match.start()) + 2]

prefix = r'''
#define _POSIX_C_SOURCE 200809L
#include <stdbool.h>
#include <stdint.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <assert.h>
// Fixtures use absolute URLs. These stubs exclude iOS Foundation and logging.
static char *absolute_url(const char *base, const char *url) {
    (void)base;
    assert(strncmp(url, "https://", 8) == 0);
    return strdup(url);
}
static void tas_diag_log(const char *event, const char *detail) {
    (void)event; (void)detail;
}
'''
harness = r'''
int main(void) {
    assert(has_ad_markers("#EXTM3U\n#EXT-X-DATERANGE:CLASS=\"twitch-stitched-ad\"\n"));
    assert(has_ad_markers("#EXTM3U\n#EXT-X-DATERANGE:CLASS=\"twitch-stitched-mid\"\n"));
    assert(has_ad_markers("#EXTM3U\r\n#EXT-X-CUE-OUT:30\r\n"));
    assert(has_ad_markers("#EXTM3U\n#EXT-X-CUE-OUT\n"));
    assert(!has_ad_markers("#EXTM3U\n#EXT-X-DATERANGE:CLASS=\"twitch-stream-source\"\n#EXTINF:2,live\nhttps://cdn.test/stitched.m4s\n"));
    assert(!has_ad_markers("#EXTM3U\n#EXT-X-DATERANGE:CLASS=\"twitch-session\"\n#EXT-X-CUE-IN\n"));
    assert(!has_ad_markers(NULL));

    char value[128];
    parse_attribute("#EXT-X-STREAM-INF:CODECS=\"mp4a.40.2,hvc1.1.6\",VIDEO=\"chunked\"", "CODECS=", value, sizeof(value));
    assert(!strcmp(value, "mp4a.40.2,hvc1.1.6"));
    parse_attribute("#EXT-X-STREAM-INF:OTHER-VIDEO=\"fake\",VIDEO=\"chunked\"", "VIDEO=", value, sizeof(value));
    assert(!strcmp(value, "chunked"));
    assert(variant_codec_family("#EXT-X-STREAM-INF:CODECS=\"mp4a.40.2,hvc1.1.6\"") == 2);
    assert(variant_codec_family("#EXT-X-STREAM-INF:CODECS=\"av01.0.08M.08,mp4a.40.2\"") == 3);
    assert(variant_codec_family("#EXT-X-STREAM-INF:CODECS=\"avc1.640028\"") == 1);

    const char *master = "#EXTM3U\n"
        "#EXT-X-STREAM-INF:RESOLUTION=2560x1440,FRAME-RATE=60,CODECS=\"avc1.640028\",VIDEO=\"chunked\"\nhttps://cdn.test/avc.m3u8\n"
        "#EXT-X-STREAM-INF:RESOLUTION=2560x1440,FRAME-RATE=60,VIDEO=\"chunked\"\nhttps://cdn.test/unknown.m3u8\n"
        "#EXT-X-STREAM-INF:RESOLUTION=1920x1080,FRAME-RATE=60,CODECS=\"mp4a.40.2,hvc1.1.6\",VIDEO=\"chunked\"\nhttps://cdn.test/hevc.m3u8\n";
    char *url = variant_for_resolution(master, "", "2560x1440", "60", true, 2, "chunked");
    assert(url && !strcmp(url, "https://cdn.test/hevc.m3u8")); free(url);
    url = variant_for_resolution(master, "", "2560x1440", "60", true, 1, "chunked");
    assert(url && !strcmp(url, "https://cdn.test/avc.m3u8")); free(url);
    url = variant_for_resolution("#EXTM3U\n#EXT-X-STREAM-INF:RESOLUTION=1920x1080,CODECS=\"avc1.640028\"\nhttps://cdn.test/a.m3u8\n", "", "1920x1080", "60", true, 2, "");
    assert(!url);
    url = variant_for_resolution("#EXTM3U\n#EXT-X-STREAM-INF:CODECS=\"mp4a.40.2\",VIDEO=\"audio_only\"\nhttps://cdn.test/audio.m3u8\n", "", "1920x1080", "60", true, 1, "");
    assert(!url);
    // Audio-only playback should not select a video rendition, even when first.
    url = variant_for_resolution("#EXTM3U\n#EXT-X-STREAM-INF:RESOLUTION=1920x1080,CODECS=\"avc1.640028\"\nhttps://cdn.test/v.m3u8\n#EXT-X-STREAM-INF:CODECS=\"mp4a.40.2\",VIDEO=\"audio_only\"\nhttps://cdn.test/a.m3u8\n", "", "", "", false, 0, "audio_only");
    assert(url && !strcmp(url, "https://cdn.test/a.m3u8")); free(url);
    puts("17 VAFT parser and rendition checks passed");
}
'''
with tempfile.TemporaryDirectory() as folder:
    path = Path(folder)
    (path / "test.c").write_text(prefix + "\n\n".join(map(extract, names)) + "\n" + harness)
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                    str(path / "test.c"), "-o", str(path / "test")], check=True)
    subprocess.run([str(path / "test")], check=True)
