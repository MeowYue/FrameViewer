#include "ReviewEndpoint.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <vector>
#ifdef Q_OS_WIN
#include <fcntl.h>
#include <io.h>
#endif

namespace {

const QString currentProtocol = QStringLiteral("2026-07-28");
const QJsonArray legacyProtocols{"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};
const QJsonObject serverInfo{{"name", "frameviewer"}, {"version", FRAMEVIEWER_VERSION}};
const QJsonObject capabilities{{"tools", QJsonObject{}}};
const QString instructions = QStringLiteral(
    "Control the running local FrameViewer desktop window. Use get_state to identify clip indices, "
    "set_compare to choose a layout, set_transforms to position clips, and capture_viewport to read a project "
    "frame and its Grease Pencil data.");

QJsonObject tool(QString name, QString description, QJsonObject properties = {},
                 QJsonArray required = {}) {
    QJsonObject schema{{"type", "object"}, {"properties", properties}, {"additionalProperties", false}};
    if (!required.isEmpty()) schema.insert("required", required);
    return {{"name", name}, {"description", description}, {"inputSchema", schema},
            {"annotations", QJsonObject{{"readOnlyHint", name == "get_state"},
                                        {"openWorldHint", false}}}};
}

QJsonArray tools() {
    const QJsonObject path{{"type", "string"}, {"minLength", 1}, {"description", "Absolute local file path."}};
    const QJsonObject index{{"type", "integer"}, {"minimum", 0},
                            {"description", "Zero-based clip index from get_state."}};
    const QJsonObject frame{{"type", "integer"}, {"minimum", std::numeric_limits<int>::min()},
                            {"maximum", std::numeric_limits<int>::max()},
                            {"description", "Frame on the shared project timeline."}};
    const QJsonObject mode{{"type", "string"}, {"enum", QJsonArray{"single", "tiles", "wipe", "overlay"}}};
    const QJsonObject mix{{"type", "number"}, {"minimum", 0}, {"maximum", 1},
                          {"description", "Wipe position or overlay mix, from 0 to 1."}};
    const QJsonObject width{{"type", "integer"}, {"minimum", 64}, {"maximum", 2048}, {"default", 1280}};
    const auto numberField = [](double minimum, double maximum, const QString &description) {
        return QJsonObject{{"type", "number"}, {"minimum", minimum}, {"maximum", maximum}, {"description", description}};
    };
    const QJsonObject transformFields{
        {"index", index},
        {"x_percent", numberField(-1e6, 1e6, "Horizontal offset from the clip's layout position, in percent of the full viewport width. Positive moves right.")},
        {"y_percent", numberField(-1e6, 1e6, "Vertical offset from the clip's layout position, in percent of the full viewport height. Positive moves down.")},
        {"rotation_degrees", numberField(-360, 360, "Clockwise degrees about the cropped image center. A full turn is stored as zero.")},
        {"scale_percent", numberField(1, 10000, "Uniform scale. 100 is the original layout size.")}
    };
    const QJsonObject transformEdit{{"type", "object"}, {"properties", transformFields}, {"required", QJsonArray{"index"}},
                                    {"minProperties", 2}, {"additionalProperties", false}};
    const QJsonObject pencil{{"type", "string"}, {"enum", QJsonArray{"overlay", "separate", "omit"}},
        {"default", "overlay"}, {"description",
        "overlay draws the visible strokes on the PNG and returns them as JSON. separate returns a pencil-free "
        "PNG with the same stroke JSON. omit returns a pencil-free PNG and stroke presence flags only."}};
    return {
        tool("get_state", "Read the project, timeline, active comparison and each clip's index and Inspector transform."),
        tool("add_media", "Append local video files to the open review in the given order.",
             {{"paths", QJsonObject{{"type", "array"}, {"minItems", 1}, {"maxItems", 64}, {"items", path}}}}, {"paths"}),
        tool("open_project", "Open a local .frameview project. Unsaved changes must be resolved in the window first.",
             {{"path", path}}, {"path"}),
        tool("set_compare", "Choose the layout. Tiles show all clips; wipe and overlay compare the selected pair.",
             {{"mode", mode}, {"primary", index}, {"reference", index}, {"mix", mix}}, {"mode"}),
        tool("set_transforms", "Set absolute Inspector transform values for one or more clips in a single edit. "
             "Include each index once and supply at least one transform field per clip. Omitted fields retain their "
             "values. An invalid edit rejects the whole batch. Returns the updated project state.",
             {{"clips", QJsonObject{{"type", "array"}, {"minItems", 1}, {"items", transformEdit}}}}, {"clips"}),
        tool("seek_frame", "Pause the player and move the playhead to a project frame.", {{"frame", frame}}, {"frame"}),
        tool("capture_viewport", "Pause and read the current or specified project frame. The first content block is "
             "JSON text with frame, image dimensions, and grease_pencil metadata. has_strokes describes the exact "
             "frame and has_ghosts describes visible neighboring frames. Layers are in paint order with their "
             "source project frame and opacity. Each stroke has #AARRGGBB color, width and flat [x,y,...] points "
             "in reference_size coordinates. For each axis, PNG coordinate = reference coordinate * scale + offset "
             "using reference_to_image. The second content block is the PNG.",
             {{"frame", frame}, {"max_width", width}, {"grease_pencil", pencil}})
    };
}

QJsonObject error(const QJsonValue &id, int code, const QString &message, QJsonObject data = {}) {
    QJsonObject detail{{"code", code}, {"message", message}};
    if (!data.isEmpty()) detail.insert("data", data);
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", detail}};
}

QJsonObject toolError(const QString &text) {
    return {{"isError", true}, {"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", text}}}}};
}

QJsonObject callViewer(const QString &name, const QJsonObject &arguments) {
    QString reason;
    if (!fv::prepareReviewEndpoint(reason)) return toolError(reason);
    QLocalSocket socket;
    socket.setReadBufferSize(64 * 1024);
    socket.connectToServer(fv::reviewEndpointName());
    if (!socket.waitForConnected(1500))
        return toolError("Open FrameViewer on this computer and retry. " + socket.errorString());
    const QJsonObject request{{"tool", name}, {"arguments", arguments}};
    const auto bytes = QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n';
    // Drive a single exchange to its reply. A Windows pipe write can already be complete
    // when waitForBytesWritten() checks for a pending write. Never replay a review command.
    QEventLoop wait;
    QTimer deadline;
    deadline.setSingleShot(true);
    QObject::connect(&socket, &QLocalSocket::readyRead, &wait, &QEventLoop::quit);
    QObject::connect(&socket, &QLocalSocket::disconnected, &wait, &QEventLoop::quit);
    QObject::connect(&deadline, &QTimer::timeout, &wait, &QEventLoop::quit);
    if (socket.write(bytes) != bytes.size())
        return toolError("Could not queue the FrameViewer request. " + socket.errorString());
    deadline.start(45000);
    QByteArray response;
    constexpr qsizetype maxResponse = 48 * 1024 * 1024;
    for (;;) {
        response += socket.readAll();
        if (response.size() > maxResponse) return toolError("FrameViewer response is too large.");
        if (response.endsWith('\n')) break;
        if (socket.state() == QLocalSocket::UnconnectedState)
            return toolError("The FrameViewer connection closed before the complete reply arrived.");
        if (!deadline.isActive())
            return toolError("Timed out waiting for the FrameViewer reply.");
        wait.exec();
    }

    const auto reply = QJsonDocument::fromJson(response).object();
    if (!reply.value("ok").toBool())
        return toolError(reply.value("error").toString("Invalid response from FrameViewer."));
    if (!reply.value("result").isObject()) return toolError("Missing FrameViewer result.");
    auto result = reply.value("result").toObject();
    QJsonArray content;
    if (name == "capture_viewport") {
        const auto pencil = result.value("grease_pencil").toObject();
        const auto mode = arguments.value("grease_pencil").toString("overlay");
        if (pencil.value("mode") != mode || !pencil.value("has_strokes").isBool() || !pencil.value("has_ghosts").isBool())
            return toolError("The running viewer did not confirm the requested Grease Pencil mode. "
                             "Restart FrameViewer with the version supplied with this MCP helper.");
        const auto data = result.take("data");
        if (result.value("mimeType") != "image/png" || !data.isString() || data.toString().isEmpty())
            return toolError("FrameViewer did not return a PNG image.");
        content.append(QJsonObject{{"type", "image"}, {"mimeType", "image/png"}, {"data", data}});
    }
    const auto text = QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact));
    content.prepend(QJsonObject{{"type", "text"}, {"text", text}});
    return {{"content", content}};
}

QJsonObject handle(const QByteArray &line, bool &initialized) {
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson(line, &parseError);
    if (parseError.error != QJsonParseError::NoError)
        return error(QJsonValue::Null, -32700, "Invalid JSON.");
    const auto request = document.object();
    const auto id = request.value("id");
    const auto method = request.value("method").toString();
    if (request.value("jsonrpc") != "2.0" || method.isEmpty())
        return error(QJsonValue::Null, -32600, "Expected a JSON-RPC 2.0 request.");
    if (id.isUndefined()) return {}; // Notifications never receive a response.
    if (!(id.isString() || (id.isDouble() && std::trunc(id.toDouble()) == id.toDouble())))
        return error(QJsonValue::Null, -32600, "Invalid request id.");
    if (request.contains("params") && !request.value("params").isObject())
        return error(id, -32602, "Expected a params object.");
    const auto params = request.value("params").toObject();
    const auto meta = params.value("_meta").toObject();
    const auto version = meta.value("io.modelcontextprotocol/protocolVersion");
    const bool modern = !version.isUndefined();
    static const auto catalog = tools();
    auto supported = legacyProtocols;
    supported.prepend(currentProtocol);
    if (modern && version != currentProtocol)
        return error(id, -32022, "Unsupported protocol version.", {{"supported", supported}, {"requested", version}});
    if (modern && (!meta.value("io.modelcontextprotocol/clientInfo").isObject() ||
                   !meta.value("io.modelcontextprotocol/clientCapabilities").isObject()))
        return error(id, -32602, "Missing client metadata.");

    QJsonObject result;
    if (method == "initialize" && !modern) {
        const auto proposed = params.value("protocolVersion");
        if (!proposed.isString() || !params.value("clientInfo").isObject() || !params.value("capabilities").isObject())
            return error(id, -32602, "Missing initialize parameters.");
        result = {{"protocolVersion", legacyProtocols.contains(proposed) ? proposed : legacyProtocols.first()},
                  {"serverInfo", serverInfo}, {"capabilities", capabilities}, {"instructions", instructions}};
        initialized = true;
    } else if (method == "server/discover" && modern) {
        result = {{"supportedVersions", supported}, {"capabilities", capabilities}, {"instructions", instructions},
                  {"_meta", QJsonObject{{"io.modelcontextprotocol/serverInfo", serverInfo}}}};
    } else if (method == "ping") {
        result = {};
    } else if (!modern && !initialized) {
        return error(id, -32600, "Initialize the MCP session first.");
    } else if (method == "tools/list") {
        if (params.contains("cursor")) return error(id, -32602, "Unrecognized tools cursor.");
        result = {{"tools", catalog}};
    } else if (method == "tools/call") {
        const QString name = params.value("name").toString();
        const auto entry = std::find_if(catalog.begin(), catalog.end(), [&name](const QJsonValue &item) {
            return item.toObject().value("name") == name;
        });
        if (entry == catalog.end()) return error(id, -32602, "Unknown FrameViewer tool.");
        if (params.contains("arguments") && !params.value("arguments").isObject())
            return error(id, -32602, "Expected a tool arguments object.");
        const auto arguments = params.value("arguments").toObject();
        const auto properties = entry->toObject().value("inputSchema").toObject().value("properties").toObject();
        for (auto it = arguments.begin(); it != arguments.end(); ++it) {
            if (!properties.contains(it.key())) {
                result = toolError("Unrecognized argument: " + it.key());
                break;
            }
        }
        if (result.isEmpty()) result = callViewer(name, arguments);
    } else {
        return error(id, -32601, "Unknown MCP method.");
    }
    if (modern) {
        result.insert("resultType", "complete");
        if (method == "server/discover" || method == "tools/list") {
            result.insert("ttlMs", 3600000);
            result.insert("cacheScope", "public");
        }
    }
    return {{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
}

} // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
#ifdef Q_OS_WIN
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    std::ios_base::sync_with_stdio(false);
    std::vector<char> line(1024 * 1024);
    bool initialized = false;
    // Blocking stdio lives in this helper process. The player's GUI thread is independent.
    while (!std::cin.eof()) {
        std::cin.getline(line.data(), static_cast<std::streamsize>(line.size()));
        QJsonObject reply;
        if (std::cin.bad()) return 1;
        if (std::cin.fail() && !std::cin.eof()) {
            std::cin.clear();
            std::cin.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
            reply = error(QJsonValue::Null, -32600, "MCP request exceeds 1 MiB.");
        } else {
            if (std::cin.gcount() == 0) break;
            auto size = std::cin.gcount() - (std::cin.eof() ? 0 : 1);
            reply = handle(QByteArray::fromRawData(line.data(), size), initialized);
        }
        if (!reply.isEmpty()) {
            const auto encoded = QJsonDocument(reply).toJson(QJsonDocument::Compact);
            std::cout.write(encoded.constData(), encoded.size()) << '\n' << std::flush;
            if (!std::cout) return 1;
        }
    }
    return 0;
}
