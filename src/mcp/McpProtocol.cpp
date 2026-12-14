#include "McpProtocol.h"
#include "app/ReviewControl.h"
#include "app/ReviewInbox.h"
#include "app/ReviewPackage.h"
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <algorithm>
#include <cmath>
#include <limits>

static void initializeReviewKit() {
    Q_INIT_RESOURCE(review_kit);
}

namespace fv {
namespace {

const QString currentProtocol = QStringLiteral("2026-07-28");
const QJsonArray legacyProtocols{"2025-11-25", "2025-06-18", "2025-03-26"};
const QJsonObject serverInfo{{"name", "frameviewer"}, {"version", FRAMEVIEWER_VERSION}};
const QJsonObject capabilities{{"tools", QJsonObject{}}, {"resources", QJsonObject{}}};
const QString kitPrefix = QStringLiteral("frameviewer://review/");
const struct KitFile { QString part, name, mime; } kitFiles[] = {
    {"format", "Review package v1 specification and examples", "text/markdown"},
    {"schema", "Review package manifest and scene JSON Schema", "application/schema+json"},
    {"python", "frameviewer_review.py", "text/x-python"}
};
QJsonObject kitContent(const QString &uri) {
    static const bool initialized = [] { initializeReviewKit(); return true; }();
    Q_UNUSED(initialized);
    for (const auto &file : kitFiles) {
        if (uri != kitPrefix + file.part) continue;
        QFile resource(":/review-kit/" + file.part);
        if (resource.open(QIODevice::ReadOnly))
            return {{"uri", uri}, {"mimeType", file.mime}, {"text", QString::fromUtf8(resource.readAll())}};
    }
    return {};
}
const QString instructions = QStringLiteral(
    "Use list_tabs to locate reviews and new_tab to create one per animation version. Supply tab_id to "
    "edit or capture a background review without changing the visible tab. Use get_state for clip indices and "
    "project playback speeds, set_compare and set_transforms for layout, list_annotations for marked frames, and capture_viewport "
    "for the image and Grease Pencil text and stroke data. File paths belong to the connected viewer. "
    "For store-and-forward delivery, call send_review on the source viewer with the exchange server IP, "
    "its bearer token and target_id from list_receivers (or a legacy target_ip). The server holds the package until the recipient confirms receipt. "
    "To read live feedback after delivery, connect directly to the running reviewer's viewer using the LAN/VPN URL "
    "and viewer token from its About > MCP Connection. Once the reviewer opens the inbox item, list_tabs, "
    "list_annotations and capture_viewport on that endpoint include completed, unsaved marks. "
    "Read get_review_kit (format, schema or python) or resources at frameviewer://review/{format,schema,python} "
    "for the full archive layout, project/annotation schema and standalone Python pack/send client. "
    "For direct delivery to another machine, save a .frameviewpkg with the ORIGINAL media on the source, "
    "call submit_review on the destination, then upload the file bytes using the returned path on that same "
    "authenticated HTTP origin. Use the bearer credential in the Authorization header only.");

QJsonObject tool(QString name, QString description, QJsonObject properties = {}, QJsonArray required = {}) {
    if (name != "list_receivers" && name != "list_tabs" && name != "new_tab" && name != "submit_review" && name != "get_review_kit")
        properties.insert(
            "tab_id",
            QJsonObject{
                {"type", "string"},
                {"minLength", 1},
                {"description", "Tab identifier from list_tabs. Defaults to the visible tab for project operations."}});
    QJsonObject schema{{"type", "object"}, {"properties", properties}, {"additionalProperties", false}};
    if (!required.isEmpty()) schema.insert("required", required);
    if (name == "send_review") schema.insert("oneOf", QJsonArray{
        QJsonObject{{"required", QJsonArray{"target_id"}}}, QJsonObject{{"required", QJsonArray{"target_ip"}}}});
    return {{"name", name},
            {"description", description},
            {"inputSchema", schema},
            {"annotations",
             QJsonObject{{"readOnlyHint", name == "list_receivers" || name == "get_state" || name == "list_tabs" || name == "list_annotations" || name == "get_review_kit"},
                         {"openWorldHint", name == "send_review" || name == "list_receivers"}}}};
}

QJsonArray tools() {
    const QJsonObject path{{"type", "string"},
                           {"minLength", 1},
                           {"description", "Absolute file path on the machine running FrameViewer."}};
    const QJsonObject index{
        {"type", "integer"}, {"minimum", 0}, {"description", "Zero-based clip index from get_state."}};
    const QJsonObject frame{{"type", "integer"},
                            {"minimum", std::numeric_limits<int>::min()},
                            {"maximum", std::numeric_limits<int>::max()},
                            {"description", "Frame on the shared project timeline."}};
    const QJsonObject mode{{"type", "string"}, {"enum", QJsonArray{"single", "tiles", "wipe", "overlay"}}};
    const QJsonObject mix{{"type", "number"},
                          {"minimum", 0},
                          {"maximum", 1},
                          {"description", "Wipe position or overlay mix, from 0 to 1."}};
    const QJsonObject width{{"type", "integer"}, {"minimum", 64}, {"maximum", 2048}, {"default", 1280}};
    const auto numberField = [](double minimum, double maximum, const QString &description) {
        return QJsonObject{
            {"type", "number"}, {"minimum", minimum}, {"maximum", maximum}, {"description", description}};
    };
    const QJsonObject transformFields{
        {"index", index},
        {"x_percent", numberField(-1e6, 1e6,
                                  "Horizontal offset from the clip's layout position, in percent of the full viewport "
                                  "width. Positive moves right.")},
        {"y_percent", numberField(-1e6, 1e6,
                                  "Vertical offset from the clip's layout position, in percent of the full viewport "
                                  "height. Positive moves down.")},
        {"rotation_degrees",
         numberField(-360, 360, "Clockwise degrees about the clip pivot. A full turn is stored as zero.")},
        {"pivot_x_percent", numberField(-1e6, 1e6, "Local horizontal pivot from cropped image center. Both pivot coordinates use percent of unscaled cropped display width; positive x is right. Moving the pivot alone preserves the image.")},
        {"pivot_y_percent", numberField(-1e6, 1e6, "Local vertical pivot from cropped image center in percent of its width, positive down. For a combined edit the pivot is placed before rotating or scaling.")},
        {"pivot_anchor_x_percent", numberField(-1e9, 1e9, "Placed pivot X relative to layout center before viewport translation, in percent of cropped display width. Omit anchor fields when moving a pivot interactively; copy both to reproduce get_state exactly.")},
        {"pivot_anchor_y_percent", numberField(-1e9, 1e9, "Placed pivot Y, same units as pivot_anchor_x_percent. A supplied anchor overrides automatic compensation.")},
        {"pivot_angle_degrees", numberField(-360, 360, "Clockwise manipulator orientation relative to clip rotation. Changing the axes alone keeps the image still.")},
        {"scale_percent", numberField(1, 10000, "Uniform scale. 100 is the original layout size.")}};
    const QJsonObject transformEdit{{"type", "object"},
                                    {"properties", transformFields},
                                    {"required", QJsonArray{"index"}},
                                    {"minProperties", 2},
                                    {"additionalProperties", false}};
    const QJsonObject pencil{
        {"type", "string"},
        {"enum", QJsonArray{"overlay", "separate", "omit"}},
        {"default", "overlay"},
        {"description",
         "overlay draws the visible text and strokes on the PNG and returns them as JSON. separate returns a "
         "pencil-free "
         "PNG with the same annotation JSON. omit returns a pencil-free PNG and annotation presence flags only."}};
    const QJsonObject dim{{"type", "integer"}, {"minimum", 1}, {"maximum", 32768}};
    const QJsonObject pixel{{"type", "number"}, {"minimum", 0}};
    const QJsonObject color{{"type", "string"}, {"pattern", "^#([0-9a-fA-F]{6}|[0-9a-fA-F]{8})$"}};
    const QJsonObject sizeBytes{{"type", "integer"}, {"minimum", 1}, {"maximum", maxReviewPackageBytes}};
    return {
        tool("get_review_kit",
             "Read the full .frameviewpkg binary format and examples (format), JSON Schema for its manifest and scene "
             "(schema), or the exact source of the standalone Python 3 pack/send client (python). "
             "Save the python text as frameviewer_review.py. All three are also listed as MCP resources.",
             {{"part", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"format", "schema", "python"}},
                                   {"default", "format"}}}}),
        tool("list_receivers", "List known computers on the review exchange with their display name, receiver_id, IP and online status. "
             "Show the choices before sending to an ambiguous recipient. Omit server_ip and server_token to use the exchange configured in About.",
             {{"server_ip", QJsonObject{{"type","string"}}}, {"server_token", QJsonObject{{"type","string"}}}}),
        tool("send_review",
             "Package a snapshot of this tab with its original media and send it to an exchange server. The target viewer "
             "can be offline. server_ip accepts a bare IP (default port 45782) or an explicit HTTP(S) IP origin. "
             "Use the exchange's server_token, or configure it in About and omit server_token for the same server. "
             "Choose exactly one target_id from list_receivers or a legacy target_ip. Use a stable request_id UUID when retrying the same snapshot. "
             "Returns review_id and exchange status after upload. The tab's save path and edits are preserved.",
             {{"server_ip", QJsonObject{{"type","string"}}}, {"server_token", QJsonObject{{"type","string"}}},
              {"target_id", QJsonObject{{"type","string"},{"format","uuid"}}}, {"target_ip", QJsonObject{{"type","string"}}}, {"title", QJsonObject{{"type","string"},{"maxLength",256}}},
              {"note", QJsonObject{{"type","string"},{"maxLength",4096},
                                   {"description","Optional project-wide plain text, up to 4096 UTF-16 code units. Overrides metadata.note only in the submitted snapshot. An empty string clears it."}}},
              {"request_id", QJsonObject{{"type","string"},{"format","uuid"}}}}, {"server_ip"}),
        tool("submit_review",
             "Deliver a review directly to this viewer's inbox. For format, schema and a Python packer use get_review_kit. Save the project "
             "as a .frameviewpkg containing all original videos. Supply its exact file size in bytes and a title. "
             "Resolve upload_path relative to this MCP URL and PUT the raw file on the SAME origin, with the "
             "same Authorization: Bearer header, Content-Length, and Content-Type: application/octet-stream. "
             "The recipient sees progress and receives an unread review after successful verification.",
             {{"title", QJsonObject{{"type", "string"}, {"minLength", 1}, {"maxLength", 256}}},
              {"size_bytes", sizeBytes}},
             {"title", "size_bytes"}),
        tool("rename_tab", "Give a review tab a recognizable name.",
             {{"name", QJsonObject{{"type", "string"}, {"minLength", 1}, {"maxLength", 160}}}}, {"name"}),
        tool("add_text_annotation",
             "Attach plain Unicode text to a project frame. Use the pixel dimensions "
             "of a capture of that frame; x and y position the top left of the text in capture pixels. "
             "Omitted font size and color use the current Grease Pencil settings.",
             {{"frame", frame},
              {"image_width", dim},
              {"image_height", dim},
              {"x", pixel},
              {"y", pixel},
              {"text", QJsonObject{{"type", "string"}, {"minLength", 1}, {"maxLength", 4096}}},
              {"font_size", numberField(1, 1024, "Font size in capture pixels.")},
              {"rotation_degrees", numberField(-360, 360, "Clockwise rotation around the text origin. Defaults to zero.")},
              {"color", color}},
             {"frame", "image_width", "image_height", "x", "y", "text"}),
        tool("add_stroke_annotation",
             "Draw one Grease Pencil stroke on a project frame, using pixel "
             "coordinates in a capture of that frame (top-left origin). A single point paints a dot. "
             "Omitted width and color use the current settings for that brush.",
             {{"frame", frame},
              {"image_width", dim},
              {"image_height", dim},
              {"color", color},
              {"marker", QJsonObject{{"type", "boolean"}, {"default", false},
                                     {"description", "Highlight under ordinary strokes and text. Markers ignore color alpha "
                                                     "and share a 40% opacity cap even when overlapping."}}},
              {"points", QJsonObject{{"type", "array"},
                                     {"minItems", 2},
                                     {"maxItems", 16384},
                                     {"items", pixel},
                                     {"description", "Flat [x,y,...] pixel pairs."}}},
              {"width", numberField(0.25, 256, "Line width in capture pixels.")}},
             {"frame", "image_width", "image_height", "points"}),
        tool("list_tabs", "List open tabs in display order and identify the visible tab."),
        tool("new_tab",
             "Create an empty project tab and return its state. Use activate=false to prepare a preview in the "
             "background.",
             {{"activate", QJsonObject{{"type", "boolean"}, {"default", true}}}}),
        tool("switch_tab", "Show a project tab in the viewer and return its state.", {}, {"tab_id"}),
        tool("close_tab", "Close a saved or empty tab. Save unsaved edits first. Returns the remaining tabs.", {},
             {"tab_id"}),
        tool("get_state",
             "Read project_note, timeline, active comparison and each clip's index and Inspector transform. "
             "focus_range gives the inclusive timeline view. Full-project seeks remain available. "
             "playback_speed.global is the project multiplier. playback_speed.ranges is a sorted array of "
             "{first, last, rate} with inclusive, nonoverlapping project frames. effective_playback_rate is global "
             "multiplied by the matching local rate, or global alone outside any range."),
        tool("add_media", "Append local videos or still images to the open review in the given order. Still images are held on every project frame.",
             {{"paths", QJsonObject{{"type", "array"}, {"minItems", 1}, {"maxItems", 64}, {"items", path}}}},
             {"paths"}),
        tool(
            "remove_media",
            "Remove one clip from this project by index and return the updated indices. The source file stays on disk.",
            {{"index", index}}, {"index"}),
        tool("reload_media",
             "Reopen a clip from its source path after a new preview render. Keeps its project placement, timing "
             "settings and annotations.",
             {{"index", index}}, {"index"}),
        tool("list_annotations", "List marked project frames with stroke counts (including markers) and text counts. "
                                 "Use capture_viewport to read individual marks."),
        tool("save_project",
             "Save this project. Supply a new absolute .frameview or .frameviewpkg path for Save As; use .frameviewpkg "
             "to bundle the original videos for remote review. Omit path to update its current project file.",
             {{"path", path}}),
        tool("open_project",
             "Open a .frameview project or portable .frameviewpkg on the viewer machine in its own tab, or show its "
             "existing tab. With tab_id, load into that tab without switching focus. Save dirty target tabs first.",
             {{"path", path}}, {"path"}),
        tool("set_compare", "Choose the layout. Tiles show all clips; wipe and overlay compare the selected pair.",
             {{"mode", mode}, {"primary", index}, {"reference", index}, {"mix", mix}}, {"mode"}),
        tool("set_transforms",
             "Set absolute Inspector transform values for one or more clips in a single edit. "
             "Include each index once and supply at least one transform field per clip. Omitted fields retain their "
             "values. An invalid edit rejects the whole batch. Returns the updated project state.",
             {{"clips", QJsonObject{{"type", "array"}, {"minItems", 1}, {"items", transformEdit}}}}, {"clips"}),
        tool("seek_frame", "Pause the player and move the playhead to a project frame.", {{"frame", frame}}, {"frame"}),
        tool("capture_viewport",
             "Pause and read the current or specified project frame. The first content block is "
             "JSON text with frame, image dimensions, playback_speed, effective_playback_rate at this frame and "
             "grease_pencil metadata. Frame numbering is independent of speed. has_text and has_strokes describe "
             "the exact frame and has_ghosts describes visible neighboring frames. Layers include their "
             "source project frame and opacity. Layer texts include the original Unicode text, position, color, "
             "font_size, optional clockwise rotation_degrees about the text origin (default 0), and paint order. "
             "Each stroke has #AARRGGBB color, width and flat [x,y,...] points "
             "in reference_size coordinates. Strokes with marker=true render together below all other marks, "
             "using the last marker color at overlaps and at most 40% opacity in total. "
             "For each axis, PNG coordinate = reference coordinate * scale + offset "
             "using reference_to_image. The second content block is the PNG.",
             {{"frame", frame}, {"max_width", width}, {"grease_pencil", pencil}})};
}

QJsonObject error(const QJsonValue &id, int code, const QString &message, QJsonObject data = {}) {
    QJsonObject detail{{"code", code}, {"message", message}};
    if (!data.isEmpty()) detail.insert("data", data);
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", detail}};
}

QJsonObject toolError(const QString &text) {
    return {{"isError", true}, {"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", text}}}}};
}

QJsonObject formatToolResult(const QString &name, const QJsonObject &reply) {
    if (!reply.value("ok").toBool()) return toolError(reply.value("error").toString("The review operation failed."));
    auto data = reply.value("result").toObject();
    QJsonArray content;
    if (name == "capture_viewport") {
        const auto image = data.take("data");
        if (data["mimeType"] != "image/png" || image.toString().isEmpty())
            return toolError("FrameViewer did not return a PNG image.");
        content.append(QJsonObject{{"type", "image"}, {"mimeType", "image/png"}, {"data", image}});
    }
    content.prepend(
        QJsonObject{{"type", "text"}, {"text", QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Compact))}});
    return {{"content", content}};
}

QByteArray decodedHeader(const QByteArray &value) {
    if (!value.startsWith("=?base64?") || !value.endsWith("?=")) return value;
    const auto parsed =
        QByteArray::fromBase64Encoding(value.mid(9, value.size() - 11), QByteArray::AbortOnBase64DecodingErrors);
    return parsed ? parsed.decoded : QByteArray{};
}
} // namespace

void processMcpMessage(QObject &request, const QByteArray &body, const QHash<QByteArray, QByteArray> &headers,
                       ReviewControl &control, ReviewInbox &inbox, HttpReply reply) {
    QJsonParseError parseError;
    const auto doc = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        reply(400, error(QJsonValue::Null, -32700, "Invalid JSON."));
        return;
    }
    const auto obj = doc.object();
    const auto id = obj.value("id");
    const auto method = obj.value("method").toString();
    if (obj["jsonrpc"] != "2.0" || (id.isUndefined() && method.isEmpty()) ||
        (!id.isUndefined() && !id.isString() && !(id.isDouble() && std::trunc(id.toDouble()) == id.toDouble()))) {
        reply(400, error(QJsonValue::Null, -32600, "Invalid JSON-RPC message."));
        return;
    }
    if (id.isUndefined() || (method.isEmpty() && (obj.contains("result") || obj.contains("error")))) {
        reply(202, {});
        return;
    }
    if (method.isEmpty() || (obj.contains("params") && !obj.value("params").isObject())) {
        reply(400, error(id, -32600, "Expected a method name and a params object."));
        return;
    }
    const auto params = obj.value("params").toObject();
    const auto meta = params.value("_meta").toObject();
    const auto bodyVersion = meta.value("io.modelcontextprotocol/protocolVersion");
    const auto headerVersion = QString::fromLatin1(headers.value("mcp-protocol-version"));
    auto supported = legacyProtocols;
    supported.prepend(currentProtocol);
    const bool modern = !bodyVersion.isUndefined() || headerVersion == currentProtocol;
    if ((modern && bodyVersion.toString() != currentProtocol) ||
        (!headerVersion.isEmpty() && !supported.contains(headerVersion))) {
        if (!bodyVersion.isUndefined() && bodyVersion.toString() != headerVersion) {
            reply(400, error(id, -32020, "MCP-Protocol-Version differs from request metadata."));
        } else if (bodyVersion.isUndefined() && modern) {
            reply(400, error(id, -32020, "Missing protocol version in request metadata."));
        } else {
            reply(400, error(id, -32022, "Unsupported protocol version.",
                             {{"supported", supported}, {"requested", headerVersion}}));
        }
        return;
    }
    if (modern) {
        const auto key = method == "resources/read" ? "uri" : "name";
        const bool needsName = method == "tools/call" || method == "resources/read" || method == "prompts/get";
        if (bodyVersion.toString() != headerVersion || headers.value("mcp-method") != method.toUtf8() ||
            (needsName && (!headers.contains("mcp-name") ||
                           decodedHeader(headers.value("mcp-name")) != params.value(key).toString().toUtf8()))) {
            reply(400, error(id, -32020, "MCP metadata headers are missing or differ from the request body."));
            return;
        }
        if (!meta.value("io.modelcontextprotocol/clientInfo").isObject() ||
            !meta.value("io.modelcontextprotocol/clientCapabilities").isObject()) {
            reply(400, error(id, -32602, "Missing MCP client metadata."));
            return;
        }
    }
    const auto complete = [reply, id, modern, method](QJsonObject result) {
        if (modern) {
            result.insert("resultType", "complete");
            if (method == "server/discover" || method == "tools/list") {
                result.insert("ttlMs", 3600000);
                result.insert("cacheScope", "public");
            }
        }
        reply(200, {{"jsonrpc", "2.0"}, {"id", id}, {"result", result}});
    };
    static const auto catalog = tools();
    if (method == "initialize" && !modern) {
        const auto proposed = params.value("protocolVersion");
        if (!proposed.isString() || !params.value("clientInfo").isObject() ||
            !params.value("capabilities").isObject()) {
            reply(400, error(id, -32602, "Missing initialize parameters."));
            return;
        }
        complete({{"protocolVersion", legacyProtocols.contains(proposed) ? proposed : legacyProtocols.first()},
                  {"serverInfo", serverInfo},
                  {"capabilities", capabilities},
                  {"instructions", instructions}});
    } else if (method == "server/discover" && modern) {
        complete({{"supportedVersions", supported},
                  {"capabilities", capabilities},
                  {"instructions", instructions},
                  {"_meta", QJsonObject{{"io.modelcontextprotocol/serverInfo", serverInfo}}}});
    } else if (method == "ping") {
        complete({});
    } else if (method == "tools/list") {
        if (params.contains("cursor"))
            reply(200, error(id, -32602, "Unrecognized tools cursor."));
        else
            complete({{"tools", catalog}});
    } else if (method == "resources/list") {
        QJsonArray resources;
        for (const auto &file : kitFiles)
            resources.append(QJsonObject{{"uri", kitPrefix + file.part}, {"name", file.name}, {"mimeType", file.mime}});
        if (params.contains("cursor")) reply(200, error(id, -32602, "Unrecognized resource cursor."));
        else complete({{"resources", resources}});
    } else if (method == "resources/templates/list") {
        complete({{"resourceTemplates", QJsonArray{}}});
    } else if (method == "resources/read") {
        auto resource = kitContent(params.value("uri").toString());
        if (resource.isEmpty()) reply(200, error(id, -32002, "Unknown review resource."));
        else complete({{"contents", QJsonArray{resource}}});
    } else if (method == "tools/call") {
        const auto name = params.value("name").toString();
        const auto entry = std::find_if(catalog.begin(), catalog.end(),
                                        [&](const QJsonValue &item) { return item.toObject().value("name") == name; });
        if (entry == catalog.end()) {
            reply(200, error(id, -32602, "Unknown FrameViewer tool."));
            return;
        }
        if (params.contains("arguments") && !params.value("arguments").isObject()) {
            reply(200, error(id, -32602, "Expected a tool arguments object."));
            return;
        }
        const auto args = params.value("arguments").toObject();
        const auto schema = entry->toObject()["inputSchema"].toObject();
        const auto properties = schema["properties"].toObject();
        for (auto it = args.begin(); it != args.end(); ++it) {
            if (!properties.contains(it.key())) {
                complete(toolError("Unrecognized argument: " + it.key()));
                return;
            }
        }
        for (const auto &key : schema["required"].toArray()) {
            if (!args.contains(key.toString())) {
                complete(toolError("Missing argument: " + key.toString()));
                return;
            }
        }
        if (name == "get_review_kit") {
            const auto part = args.contains("part") ? args.value("part").toString() : QStringLiteral("format");
            const auto content = kitContent(kitPrefix + part);
            if (content.isEmpty()) complete(toolError("Choose format, schema or python."));
            else complete({{"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", content.value("text")}}}}});
            return;
        }
        if (name == "submit_review") {
            QString reason;
            const auto reviewId = inbox.reserve(args["title"].toString(), args["size_bytes"].toInteger(-1), reason);
            if (reviewId.isEmpty()) {
                complete(toolError(reason));
                return;
            }
            const QJsonObject details{
                {"review_id", reviewId}, {"method", "PUT"}, {"upload_path", "/reviews/upload/" + reviewId}};
            complete(formatToolResult(name, {{"ok", true}, {"result", details}}));
            return;
        }
        control.dispatch(request, name, args,
                         [complete, name](QJsonObject answer) { complete(formatToolResult(name, answer)); });
    } else {
        reply(modern ? 404 : 200, error(id, -32601, "Unknown MCP method."));
    }
}
} // namespace fv
