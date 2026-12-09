"""Stateless MCP discovery, review kit resources and exchange reservations."""
import base64
import json
from pathlib import Path

from storage import Problem, PACKAGE_LIMIT


LEGACY = ['2025-11-25', '2025-06-18', '2025-03-26']
CURRENT = '2026-07-28'
INFO = {'name': 'frameviewer-exchange', 'version': '1.2'}
CAPABILITIES = {'tools': {}, 'resources': {}}
ROOT = Path(__file__).resolve().parent.parent
PARTS = {
    'format': ('docs/review-package.md', 'text/markdown', 'Review package format and examples'),
    'schema': ('docs/review-package.schema.json', 'application/schema+json', 'Review manifest and project JSON Schema'),
    'python': ('tools/frameviewer_review.py', 'text/x-python', 'Standalone Python package writer and sender'),
}
BASE_URI = 'frameviewer://review/'
INSTRUCTIONS = (
    'Use get_review_kit or resources/list and resources/read for the complete .frameviewpkg wire format, '
    'manifest schema, and ready-to-run Python client. Call list_receivers, show the machines and online status, '
    'and choose target_id by the recipient’s computer name. For unnamed legacy receivers use the observed IP on '
    'this server. Call submit_review then PUT the original package bytes to upload_path on this same '
    'HTTP origin with the same Bearer credential. An offline receiver collects the package later. '
    'A queued receipt confirms server storage; delivered confirms acceptance by the destination viewer. '
    'Read submitted packages before or after delivery over GET /v1/mirror/reviews?target_ip=<ip>, then '
    'GET /v1/mirror/<review_id>/package?target_ip=<ip> with this server token. Mirrors contain submitted '
    'packages only. Return mobile annotations in a new package addressed to the chosen production machine. '
    'For live review feedback, connect directly to the running reviewer\'s viewer using the LAN/VPN MCP URL '
    'and viewer token from its About > MCP Connection (default port 45781). After the reviewer opens the '
    'inbox item, use list_tabs, list_annotations and capture_viewport there to read current images and marks.'
)
TOOLS = [
    {'name': 'get_review_kit',
     'description': 'Read the full format, JSON schema or standalone, dependency-free Python pack-and-send client.',
     'inputSchema': {'type': 'object', 'properties': {'part': {'type': 'string', 'enum': list(PARTS),
                                                                'default': 'format'}}, 'additionalProperties': False},
     'annotations': {'readOnlyHint': True, 'openWorldHint': False}},
    {'name': 'list_receivers',
     'description': 'List known review computers, including offline recipients. Show display_name, IP and online status. '
                    'Use the selected receiver_id as target_id. A legacy receiver has a null ID and name; use its IP.',
     'inputSchema': {'type': 'object', 'properties': {}, 'additionalProperties': False},
     'annotations': {'readOnlyHint': True, 'openWorldHint': False}},
    {'name': 'submit_review',
     'description': ('Reserve a durable delivery addressed by target_id from list_receivers or by legacy target_ip. The package format and Python packer are '
                     'available with get_review_kit. PUT raw .frameviewpkg bytes on this same server using upload_path, '
                     'Authorization: Bearer, Content-Length and application/octet-stream. Supply a stable UUID '
                     'request_id to retry. A queued or delivered receipt means the upload previously succeeded.'),
     'inputSchema': {'type': 'object', 'properties': {
         'target_id': {'type': 'string', 'format': 'uuid', 'description': 'Stable receiver_id from list_receivers.'},
         'target_ip': {'type': 'string', 'description': 'IPv4 or IPv6 as observed by the exchange.'},
         'title': {'type': 'string', 'minLength': 1, 'maxLength': 256},
         'size_bytes': {'type': 'integer', 'minimum': 1, 'maximum': PACKAGE_LIMIT},
         'request_id': {'type': 'string', 'format': 'uuid'}},
         'required': ['title', 'size_bytes'], 'oneOf': [{'required': ['target_id']}, {'required': ['target_ip']}],
         'additionalProperties': False},
     'annotations': {'openWorldHint': True}},
]


def resources():
    return [{'uri': BASE_URI + key, 'name': label, 'mimeType': mime} for key, (_, mime, label) in PARTS.items()]


def kit(part):
    if not isinstance(part, str) or part not in PARTS:
        raise Problem(400, 'Choose format, schema or python.')
    path = ROOT / PARTS[part][0]
    try:
        return path.read_text(encoding='utf-8')
    except OSError:
        raise Problem(503, 'The review kit is missing from this server installation.') from None


def tool_text(text, error=False):
    return {'content': [{'type': 'text', 'text': text}], 'isError': error}


def handle(message, headers, spool, peer=None):
    if not isinstance(message, dict):
        message = {}
    request_id = message.get('id')
    method = message.get('method')
    params = message.get('params', {})

    def error(code, text, status=200):
        return status, {'jsonrpc': '2.0', 'id': request_id, 'error': {'code': code, 'message': text}}

    if message.get('jsonrpc') != '2.0' or not isinstance(method, str) or not isinstance(params, dict):
        return error(-32600, 'Invalid JSON-RPC request.', 400)
    if 'id' not in message:
        return 202, None
    if type(request_id) not in (str, int):
        return error(-32600, 'Invalid request ID.', 400)
    meta = params.get('_meta', {})
    if not isinstance(meta, dict):
        return error(-32602, 'Invalid metadata.', 400)
    body_version = meta.get('io.modelcontextprotocol/protocolVersion')
    header_version = headers.get('MCP-Protocol-Version')
    modern = body_version is not None or header_version == CURRENT
    if header_version and header_version not in LEGACY + [CURRENT]:
        return error(-32022, 'Unsupported MCP protocol version.', 400)
    if modern:
        if body_version != CURRENT or header_version != CURRENT or headers.get('Mcp-Method') != method:
            return error(-32020, 'MCP metadata headers differ from the request.', 400)
        if method in ('tools/call', 'resources/read'):
            name = headers.get('Mcp-Name', '')
            if name.startswith('=?base64?') and name.endswith('?='):
                try:
                    name = base64.b64decode(name[9:-2], validate=True).decode('utf-8')
                except (ValueError, UnicodeError):
                    return error(-32020, 'Invalid MCP name header.', 400)
            if name != params.get('name' if method == 'tools/call' else 'uri'):
                return error(-32020, 'MCP name header differs from the request.', 400)
        if not all(isinstance(meta.get('io.modelcontextprotocol/' + key), dict)
                   for key in ('clientInfo', 'clientCapabilities')):
            return error(-32602, 'Missing client metadata.', 400)

    if method == 'initialize' and not modern:
        if not (isinstance(params.get('protocolVersion'), str) and isinstance(params.get('clientInfo'), dict)
                and isinstance(params.get('capabilities'), dict)):
            return error(-32602, 'Missing initialize parameters.', 400)
        version = params['protocolVersion']
        result = {'protocolVersion': version if version in LEGACY else LEGACY[0],
                  'serverInfo': INFO, 'capabilities': CAPABILITIES, 'instructions': INSTRUCTIONS}
    elif method == 'server/discover' and modern:
        result = {'supportedVersions': [CURRENT] + LEGACY, 'capabilities': CAPABILITIES,
                  'instructions': INSTRUCTIONS, '_meta': {'io.modelcontextprotocol/serverInfo': INFO}}
    elif method == 'ping':
        result = {}
    elif method in ('tools/list', 'resources/list'):
        if 'cursor' in params:
            return error(-32602, 'Unknown cursor.')
        result = {'tools': TOOLS} if method == 'tools/list' else {'resources': resources()}
    elif method == 'resources/read':
        item = next((item for item in resources() if item['uri'] == params.get('uri')), None)
        if not item:
            return error(-32002, 'Resource not found.')
        try:
            content = kit(item['uri'][len(BASE_URI):])
        except Problem as problem:
            return error(-32603, str(problem))
        result = {'contents': [{'uri': item['uri'], 'mimeType': item['mimeType'], 'text': content}]}
    elif method == 'tools/call':
        name = params.get('name')
        args = params.get('arguments', {})
        if not isinstance(args, dict):
            return error(-32602, 'Supply an arguments object.')
        try:
            if name == 'get_review_kit':
                if set(args) - {'part'}:
                    raise Problem(400, 'Unknown kit argument.')
                result = tool_text(kit(args.get('part', 'format')))
            elif name == 'list_receivers':
                if args:
                    raise Problem(400, 'list_receivers takes no arguments.')
                result = tool_text(json.dumps(spool.list_receivers(), ensure_ascii=False))
            elif name == 'submit_review':
                result = tool_text(json.dumps(spool.reserve(args, peer=peer), ensure_ascii=False))
            else:
                return error(-32602, 'Unknown exchange tool.')
        except Problem as problem:
            result = tool_text(str(problem), error=True)
    else:
        return error(-32601, 'Method not found.', 404 if modern else 200)
    if modern:
        result['resultType'] = 'complete'
        if method in ('server/discover', 'tools/list', 'resources/list'):
            result.update(ttlMs=3600000, cacheScope='public')
    return 200, {'jsonrpc': '2.0', 'id': request_id, 'result': result}
