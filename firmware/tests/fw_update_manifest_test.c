/* OTA authority boundary: malformed metadata must never authorize a flash. */
#include "../components/kbx_core/fw_update_manifest.h"
#include "cJSON.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char valid[] = "{\"schema_version\":1,\"board\":\"" FW_UPDATE_BOARD "\","
    "\"version\":\"0.40.0\",\"source_sha\":\"0123456789abcdef0123456789abcdef01234567\","
    "\"sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
    "\"elf_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\",\"size\":4096}";

static void reject(const char *key, const char *replacement)
{
    cJSON *json = cJSON_Parse(valid);
    cJSON_ReplaceItemInObjectCaseSensitive(json, key, cJSON_Parse(replacement));
    char *encoded = cJSON_PrintUnformatted(json);
    fw_update_manifest_t out;
    assert(!fw_update_manifest_parse(encoded, &out));
    free(encoded); cJSON_Delete(json);
}

int main(void)
{
    fw_update_manifest_t out;
    assert(fw_update_manifest_parse(valid, &out));
    assert(out.size == 4096 && out.sha256[31] == 0xaa && out.elf_sha256[31] == 0xbb);
    char url[512];
    assert(fw_update_manifest_url(&out, url, sizeof(url)));
    assert(!strcmp(url, FW_UPDATE_BASE_URL "/download/v0.40.0/kombify_box" FW_UPDATE_ASSET_SUFFIX "-0123456789abcdef0123456789abcdef01234567.bin"));
    assert(!fw_update_manifest_url(&out, url, 8));
    /* A pinned release only widens the version token of the manifest URL. */
    assert(fw_update_manifest_version_url("0.31.0", url, sizeof(url)));
    assert(!strcmp(url, FW_UPDATE_BASE_URL "/download/v0.31.0/box-firmware" FW_UPDATE_ASSET_SUFFIX ".json"));
    assert(fw_update_manifest_version_url(NULL, url, sizeof(url)) && !strcmp(url, FW_UPDATE_MANIFEST_URL));
    assert(fw_update_release_url_allowed(url));
    assert(!fw_update_manifest_version_url("0.31.0/../x", url, sizeof(url)));
    assert(!fw_update_manifest_version_url("0.31.0?x=1", url, sizeof(url)));
    assert(!fw_update_manifest_version_url("0.31.0#a", url, sizeof(url)));
    assert(fw_update_release_url_allowed(FW_UPDATE_MANIFEST_URL));
    assert(fw_update_release_url_allowed("https://release-assets.githubusercontent.com/github-production-release-asset/asset?signature=public"));
    assert(!fw_update_release_url_allowed("http://github.com/kombifyio/Box/releases/latest"));
    /* The former SpeechKit release channel is no longer an image authority. */
    assert(!fw_update_release_url_allowed("https://github.com/kombifyio/SpeechKit/releases/latest/download/box-firmware.json"));
    assert(!fw_update_release_url_allowed("https://github.com@evil.test/kombifyio/Box/releases/latest"));
    assert(!fw_update_release_url_allowed("https://github.com/kombifyio/Other/releases/latest"));
    assert(!fw_update_release_url_allowed("https://release-assets.githubusercontent.com.evil.test/file"));
    assert(!fw_update_release_url_allowed("https://release-assets.githubusercontent.com:443/file"));
    assert(!fw_update_release_url_allowed("https://github.com/kombifyio/Box/releases/../../Other/releases/latest"));
    assert(!fw_update_release_url_allowed("https://release-assets.githubusercontent.com/file\r\nOther: x"));
    reject("schema_version", "2");
    reject("board", "\"other-board\"");
    reject("size", "0"); reject("size", "6291457"); reject("size", "4096.5");
    reject("size", "\"4096\""); reject("size", "1e100");
    reject("sha256", "\"aa\"");
    reject("sha256", "\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaag\"");
    reject("source_sha", "\"../other-repo\"");
    reject("version", "\"0.40.0/../../other\"");
    reject("version", "\"0.40.0?x=other\"");
    reject("version", "\"\"");
    char ambiguous[2200];
    snprintf(ambiguous, sizeof(ambiguous), "{\"board\":\"other\",%s", valid + 1);
    assert(!fw_update_manifest_parse(ambiguous, &out));
    snprintf(ambiguous, sizeof(ambiguous), "%s trailing", valid);
    assert(!fw_update_manifest_parse(ambiguous, &out));
    snprintf(ambiguous, sizeof(ambiguous), "{\"version\":\"0.40.0\\u0000/other\",%s", valid + 1);
    assert(!fw_update_manifest_parse(ambiguous, &out));
    /* Closed member set: an unknown field rides along nowhere, a duplicated
     * known field still refuses, and nested junk is not a member at all. */
    snprintf(ambiguous, sizeof(ambiguous), "{\"signature\":\"aa\",%s", valid + 1);
    assert(!fw_update_manifest_parse(ambiguous, &out));
    snprintf(ambiguous, sizeof(ambiguous), "{\"size\":4096,%s", valid + 1);
    assert(!fw_update_manifest_parse(ambiguous, &out));
    snprintf(ambiguous, sizeof(ambiguous), "{\"extra\":{\"nested\":1},%s", valid + 1);
    assert(!fw_update_manifest_parse(ambiguous, &out));
    /* The probed board selects and must match the manifest: a 1.85C box
     * never accepts the RLCD manifest, and each board keeps its asset names. */
    static const char rlcd[] = "waveshare-esp32s3-rlcd-4.2";
    assert(!fw_update_manifest_parse_board(valid, rlcd, &out));
    char rlcd_manifest[sizeof(valid) + 32];
    snprintf(rlcd_manifest, sizeof(rlcd_manifest), "{\"schema_version\":1,\"board\":\"%s\",%s", rlcd,
             strstr(valid, "\"version\""));
    assert(!fw_update_manifest_parse(rlcd_manifest, &out));
    assert(fw_update_manifest_parse_board(rlcd_manifest, rlcd, &out) && !strcmp(out.board, rlcd));
    assert(fw_update_manifest_url(&out, url, sizeof(url)));
    assert(!strcmp(url, FW_UPDATE_BASE_URL "/download/v0.40.0/kombify_box-waveshare-esp32s3-rlcd-4.2-0123456789abcdef0123456789abcdef01234567.bin"));
    assert(fw_update_manifest_version_url_board(rlcd, NULL, url, sizeof(url)) &&
           !strcmp(url, FW_UPDATE_BASE_URL "/latest/download/box-firmware-waveshare-esp32s3-rlcd-4.2.json"));
    assert(fw_update_manifest_version_url_board(FW_UPDATE_LEGACY_BOARD, NULL, url, sizeof(url)) &&
           !strcmp(url, FW_UPDATE_BASE_URL "/latest/download/box-firmware.json"));
    assert(!fw_update_manifest_version_url_board("../other", NULL, url, sizeof(url)));
    assert(!fw_update_manifest_parse_board(valid, "", &out));
    /* Image board marker right after esp_app_desc_t. */
    uint8_t head[FW_IMAGE_HEAD_SIZE] = {0};
    char board[FW_UPDATE_BOARD_MAX];
    head[0] = 0xE9;
    head[32] = 0x32; head[33] = 0x54; head[34] = 0xCD; head[35] = 0xAB;
    assert(!fw_update_image_board(head, sizeof(head), board, sizeof(board)));   /* no marker (old image) */
    fw_image_board_t marker = { FW_IMAGE_BOARD_MAGIC, FW_IMAGE_BOARD_VERSION, "waveshare-esp32s3-rlcd-4.2" };
    memcpy(head + FW_IMAGE_BOARD_OFFSET, &marker, sizeof(marker));
    assert(fw_update_image_board(head, sizeof(head), board, sizeof(board)) && !strcmp(board, rlcd));
    assert(!fw_update_image_board(head, sizeof(head) - 1, board, sizeof(board)));
    head[0] = 0xE8;
    assert(!fw_update_image_board(head, sizeof(head), board, sizeof(board)));
    head[0] = 0xE9;
    memset(head + FW_IMAGE_BOARD_OFFSET + 8, 'a', sizeof(marker.board));   /* unterminated */
    assert(!fw_update_image_board(head, sizeof(head), board, sizeof(board)));
    /* Anti-rollback of the release channel: numeric order, never backwards
     * without a pinned version, and no order for a non numeric build. */
    assert(fw_update_version_compare("0.78.18", "0.78.9") == 1);
    assert(fw_update_version_compare("0.78.9", "0.78.18") == -1);
    assert(fw_update_version_compare("1.0.0", "1.0") == 0);
    assert(fw_update_version_compare("0.79", "0.78.99") == 1);
    assert(fw_update_version_compare("0.78.18", "0.78.18") == 0);
    assert(fw_update_version_compare("0.1.0-dev", "0.1.0") == FW_UPDATE_VERSION_INCOMPARABLE);
    assert(fw_update_version_compare(NULL, "0.1.0") == FW_UPDATE_VERSION_INCOMPARABLE);
    assert(fw_update_version_compare("0..1", "0.1") == FW_UPDATE_VERSION_INCOMPARABLE);
    assert(fw_update_version_compare("18446744073709551616.0", "1.0") == FW_UPDATE_VERSION_INCOMPARABLE);
    assert(fw_update_is_downgrade("0.78.18", "0.78.9", false));
    assert(!fw_update_is_downgrade("0.78.18", "0.78.9", true));      /* the account pinned it */
    assert(!fw_update_is_downgrade("0.78.9", "0.78.18", false));     /* an update */
    assert(!fw_update_is_downgrade("0.78.18", "0.78.18", false));    /* the same image */
    assert(!fw_update_is_downgrade("0.1.0-dev", "0.1.0", false));    /* no order exists */
    /* Kombify release assets host allowlist and evil-host rejections. */
    assert(fw_update_release_url_allowed(FW_UPDATE_ASSETS_URL "/latest/box-firmware.json"));
    assert(fw_update_release_url_allowed(FW_UPDATE_ASSETS_URL "/v0.80.7/kombify_box-waveshare-esp32c6-touch-amoled-1.8.bin"));
    assert(!fw_update_release_url_allowed("http://assets.kombify.io/box/releases/latest/box-firmware.json"));
    assert(!fw_update_release_url_allowed("https://assets.kombify.io/other/box-firmware.json"));
    assert(!fw_update_release_url_allowed("https://assets.kombify.io.evil.test/box/releases/latest/box-firmware.json"));
    assert(!fw_update_release_url_allowed("https://assets.kombify.io@evil.test/box/releases/latest/box-firmware.json"));
    assert(!fw_update_release_url_allowed(FW_UPDATE_ASSETS_URL "/../other/box-firmware.json"));
    assert(!fw_update_release_url_allowed(FW_UPDATE_ASSETS_URL "/v0.80.7/.."));
    assert(!fw_update_release_url_allowed(FW_UPDATE_ASSETS_URL "/latest/box-firmware.json#frag"));
    assert(!fw_update_release_url_allowed(FW_UPDATE_ASSETS_URL "/latest/box-firmware.json\r\nX-Bad: 1"));
    /* Web-Endpoint resolver parser: strict schema, chip, match_kind and URL authority. */
    char resolved[FW_UPDATE_BOARD_MAX];
    static const char resolver_exact[] =
        "{\"schema_version\":1,\"chip\":\"esp32s3\",\"matched_board\":\"waveshare-esp32s3-rlcd-4.2\","
        "\"match_kind\":\"exact\",\"manifest_url\":\"" FW_UPDATE_BASE_URL "/latest/download/box-firmware-waveshare-esp32s3-rlcd-4.2.json\"}";
    assert(fw_update_resolver_parse(resolver_exact, "esp32s3", resolved, sizeof(resolved)));
    assert(!strcmp(resolved, "waveshare-esp32s3-rlcd-4.2"));
    static const char resolver_variant[] =
        "{\"schema_version\":1,\"chip\":\"esp32s3\",\"matched_board\":\"waveshare-esp32s3-touch-lcd-1.85\","
        "\"match_kind\":\"pin_variant\",\"confidence\":0.95,"
        "\"manifest_url\":\"" FW_UPDATE_ASSETS_URL "/latest/box-firmware.json\"}";
    assert(fw_update_resolver_parse(resolver_variant, "esp32s3", resolved, sizeof(resolved)));
    assert(!strcmp(resolved, "waveshare-esp32s3-touch-lcd-1.85"));
    /* Reject unknown/untrusted match kinds, chip mismatch, bad schema, evil URLs, bad boards, duplicates, trailing junk. */
    assert(!fw_update_resolver_parse(
        "{\"schema_version\":1,\"chip\":\"esp32s3\",\"matched_board\":\"waveshare-esp32s3-rlcd-4.2\","
        "\"match_kind\":\"unknown\",\"manifest_url\":\"" FW_UPDATE_ASSETS_URL "/latest/box-firmware.json\"}",
        "esp32s3", resolved, sizeof(resolved)) && resolved[0] == '\0');
    assert(!fw_update_resolver_parse(resolver_exact, "esp32c6", resolved, sizeof(resolved)));
    assert(!fw_update_resolver_parse(resolver_exact, "esp32s3", resolved, 8));
    assert(!fw_update_resolver_parse(
        "{\"schema_version\":2,\"chip\":\"esp32s3\",\"matched_board\":\"waveshare-esp32s3-rlcd-4.2\","
        "\"match_kind\":\"exact\",\"manifest_url\":\"" FW_UPDATE_ASSETS_URL "/latest/box-firmware.json\"}",
        "esp32s3", resolved, sizeof(resolved)));
    assert(!fw_update_resolver_parse(
        "{\"schema_version\":1,\"chip\":\"esp32s3\",\"matched_board\":\"../evil\","
        "\"match_kind\":\"exact\",\"manifest_url\":\"" FW_UPDATE_ASSETS_URL "/latest/box-firmware.json\"}",
        "esp32s3", resolved, sizeof(resolved)));
    assert(!fw_update_resolver_parse(
        "{\"schema_version\":1,\"chip\":\"esp32s3\",\"matched_board\":\"\","
        "\"match_kind\":\"exact\",\"manifest_url\":\"" FW_UPDATE_ASSETS_URL "/latest/box-firmware.json\"}",
        "esp32s3", resolved, sizeof(resolved)));
    assert(!fw_update_resolver_parse(
        "{\"schema_version\":1,\"chip\":\"esp32s3\",\"matched_board\":\"waveshare-esp32s3-rlcd-4.2\","
        "\"match_kind\":\"exact\",\"manifest_url\":\"https://evil.test/box-firmware.json\"}",
        "esp32s3", resolved, sizeof(resolved)));
    assert(!fw_update_resolver_parse(
        "{\"schema_version\":1,\"chip\":\"esp32s3\",\"matched_board\":\"waveshare-esp32s3-rlcd-4.2\","
        "\"match_kind\":\"exact\",\"manifest_url\":\"http://assets.kombify.io/box/releases/latest/box-firmware.json\"}",
        "esp32s3", resolved, sizeof(resolved)));
    assert(!fw_update_resolver_parse(
        "{\"matched_board\":\"other\",\"schema_version\":1,\"chip\":\"esp32s3\","
        "\"matched_board\":\"waveshare-esp32s3-rlcd-4.2\",\"match_kind\":\"exact\","
        "\"manifest_url\":\"" FW_UPDATE_ASSETS_URL "/latest/box-firmware.json\"}",
        "esp32s3", resolved, sizeof(resolved)));
    snprintf(ambiguous, sizeof(ambiguous), "%s trailing", resolver_exact);
    assert(!fw_update_resolver_parse(ambiguous, "esp32s3", resolved, sizeof(resolved)));
    puts("OTA manifest authority boundary passed");
    return 0;
}
