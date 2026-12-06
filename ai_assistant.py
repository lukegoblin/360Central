"""
360Central AI Assistant Engine (`ai_assistant.py`)
Connects any OpenAI-compatible local or remote LLM server (LM Studio, Ollama, vLLM,
OpenAI, OpenRouter, etc.) to 360Central's search, download, library, and sort pipelines.

Features:
- Toggled OFF by default (`DEFAULT_AI_SETTINGS['enabled'] = False`)
- Live model discovery via `GET <base_url>/models`
- Native OpenAI tool calling (`/v1/chat/completions`) with resilient fallback parsing
  for local models that emit `[TOOL_REQUEST]` or `<tool_call>` JSON blocks
- Compact server-side plan stashing so multi-gigabyte batch selections (e.g. 100 GB of
  N64 games) never overflow local model context windows or hallucinate filenames
- Optional AI Auto-Sort tiebreaker for ambiguous files/archives that binary header
  inspection cannot classify on its own
"""

import re
import json
import time
import uuid
import logging
import requests

logger = logging.getLogger(__name__)

# Default AI configuration (OFF by default until enabled by the user under Profile -> AI Settings)
DEFAULT_AI_SETTINGS = {
    'enabled': False,
    'provider': 'lmstudio',          # 'lmstudio' | 'ollama' | 'openai_compat'
    'base_url': 'http://127.0.0.1:1234/v1',
    'api_key': '',
    'model': '',
    'temperature': 0.2,
    'max_steps': 8,
    'auto_sort_fallback': True,
    'timeout': 120,
}


def normalize_base_url(url):
    """Normalize an OpenAI-compatible server URL (auto-appends /v1 when omitted)."""
    cleaned = str(url or '').strip().rstrip('/')
    if not cleaned:
        return 'http://127.0.0.1:1234/v1'
    if not cleaned.startswith(('http://', 'https://')):
        cleaned = 'http://' + cleaned
    # Strip full endpoint suffix if a user pasted .../v1/chat/completions or .../v1/models
    for suffix in ('/chat/completions', '/completions', '/models', '/responses'):
        if cleaned.lower().endswith(suffix):
            cleaned = cleaned[:-len(suffix)].rstrip('/')
    if not re.search(r'/v\d+$', cleaned, re.IGNORECASE) and not cleaned.lower().endswith('/api/v1'):
        cleaned += '/v1'
    return cleaned


def merge_ai_settings(raw):
    """Merge persisted or user-patched AI settings onto safe defaults."""
    merged = dict(DEFAULT_AI_SETTINGS)
    if not isinstance(raw, dict):
        return merged

    if 'enabled' in raw:
        merged['enabled'] = bool(raw['enabled'])
    if raw.get('provider') in ('lmstudio', 'ollama', 'openai_compat'):
        merged['provider'] = raw['provider']
    if isinstance(raw.get('base_url'), str) and raw['base_url'].strip():
        merged['base_url'] = normalize_base_url(raw['base_url'])
    if isinstance(raw.get('api_key'), str):
        merged['api_key'] = raw['api_key'].strip()
    if isinstance(raw.get('model'), str):
        merged['model'] = raw['model'].strip()
    if 'auto_sort_fallback' in raw:
        merged['auto_sort_fallback'] = bool(raw['auto_sort_fallback'])

    try:
        merged['temperature'] = max(0.0, min(1.5, float(raw.get('temperature', merged['temperature']))))
    except (TypeError, ValueError):
        pass
    try:
        merged['max_steps'] = max(1, min(20, int(raw.get('max_steps', merged['max_steps']))))
    except (TypeError, ValueError):
        pass
    try:
        merged['timeout'] = max(15, min(600, int(raw.get('timeout', merged['timeout']))))
    except (TypeError, ValueError):
        pass

    return merged


def _build_headers(api_key=''):
    headers = {
        'Content-Type': 'application/json',
        'User-Agent': '360Central/1.0',
    }
    if api_key:
        headers['Authorization'] = f'Bearer {api_key}'
    return headers


def list_available_models(base_url, api_key='', timeout=15):
    """Query `GET <base_url>/models` to test connectivity and return available model IDs."""
    norm_url = normalize_base_url(base_url)
    with requests.get(f'{norm_url}/models', headers=_build_headers(api_key), timeout=timeout) as resp:
        if not resp.ok:
            raise RuntimeError(_extract_http_error(resp))
        try:
            payload = resp.json()
        except ValueError as exc:
            raise RuntimeError(f'AI server returned invalid JSON from /models: {exc}')

    models = []
    raw_list = payload.get('data') if isinstance(payload, dict) else payload
    if isinstance(raw_list, list):
        for entry in raw_list:
            if isinstance(entry, dict) and entry.get('id'):
                models.append(str(entry['id']))
            elif isinstance(entry, str) and entry.strip():
                models.append(entry.strip())

    # Deduplicate while preserving server order (LM Studio puts loaded models first)
    seen = set()
    unique_models = []
    for m in models:
        if m not in seen:
            seen.add(m)
            unique_models.append(m)
    return {
        'connected': True,
        'base_url': norm_url,
        'models': unique_models,
        'count': len(unique_models),
    }


def strip_thinking_tags(text):
    """Strip `<think>...</think>` reasoning blocks emitted by reasoning models before displaying output."""
    if not text:
        return ''
    cleaned = re.sub(r'<think>.*?</think>', '', str(text), flags=re.DOTALL | re.IGNORECASE)
    cleaned = re.sub(r'<think>.*$', '', cleaned, flags=re.DOTALL | re.IGNORECASE)
    return cleaned.strip()


def split_thinking_and_content(text):
    """Separate `<think>...</think>` (including an in-progress unclosed `<think>` while streaming)
    from user-visible text, and hide raw fallback tool-call markers (`[TOOL_REQUEST]` / `<tool_call>`)."""
    if not text:
        return '', ''
    src = str(text)
    think_chunks = []

    def _collect_closed(m):
        if m.group(1):
            think_chunks.append(m.group(1).strip())
        return ''

    rem = re.sub(r'<think>(.*?)</think>', _collect_closed, src, flags=re.DOTALL | re.IGNORECASE)
    open_m = re.search(r'<think>(.*)$', rem, flags=re.DOTALL | re.IGNORECASE)
    if open_m:
        if open_m.group(1):
            think_chunks.append(open_m.group(1).strip())
        rem = rem[:open_m.start()]

    # Hide fallback tool-call blocks from visible streamed prose
    rem = re.sub(r'\[TOOL_REQUEST\].*?(?:\[END_TOOL_REQUEST\]|$)', '', rem, flags=re.DOTALL | re.IGNORECASE)
    rem = re.sub(r'<tool_call>.*?(?:</tool_call>|$)', '', rem, flags=re.DOTALL | re.IGNORECASE)
    # Trim incomplete trailing `<think` or `<tool_call` tag fragment while streaming
    rem = re.sub(r'<(?:t(?:h(?:i(?:n(?:k)?)?)?|o(?:o(?:l(?:_(?:c(?:a(?:l(?:l)?)?)?)?)?)?)?)?)?$', '', rem, flags=re.IGNORECASE)

    thinking = '\n\n'.join(c for c in think_chunks if c)
    return thinking, rem.strip()


def _parse_fallback_tool_calls(content):
    """Parse tool calls from message text when a local model emits `[TOOL_REQUEST]{...}[END_TOOL_REQUEST]`
    or `<tool_call>{...}</tool_call>` instead of OpenAI `tool_calls`."""
    if not content:
        return []
    calls = []
    cleaned = strip_thinking_tags(content)

    # Pattern 1: LM Studio default [TOOL_REQUEST]{...}[END_TOOL_REQUEST]
    for match in re.findall(r'\[TOOL_REQUEST\](.*?)\[END_TOOL_REQUEST\]', cleaned, flags=re.DOTALL | re.IGNORECASE):
        try:
            obj = json.loads(match.strip())
            if isinstance(obj, dict) and obj.get('name'):
                calls.append({
                    'id': f'call_{uuid.uuid4().hex[:8]}',
                    'type': 'function',
                    'function': {
                        'name': str(obj['name']),
                        'arguments': json.dumps(obj.get('arguments') or {}),
                    }
                })
        except Exception:
            continue
    if calls:
        return calls

    # Pattern 2: <tool_call>{"name": ..., "arguments": ...}</tool_call> (Qwen / Hermes format)
    for match in re.findall(r'<tool_call>(.*?)</tool_call>', cleaned, flags=re.DOTALL | re.IGNORECASE):
        try:
            obj = json.loads(match.strip())
            if isinstance(obj, dict) and obj.get('name'):
                calls.append({
                    'id': f'call_{uuid.uuid4().hex[:8]}',
                    'type': 'function',
                    'function': {
                        'name': str(obj['name']),
                        'arguments': json.dumps(obj.get('arguments') or {}),
                    }
                })
        except Exception:
            continue
    if calls:
        return calls

    # Pattern 3: Fenced JSON block (```json {"name": "<known_tool>", "arguments": {...}} ```)
    known_tools = {t['function']['name'] for t in AGENT_TOOLS}
    for match in re.findall(r'```(?:json)?\s*(\{.*?\})\s*```', cleaned, flags=re.DOTALL | re.IGNORECASE):
        try:
            obj = json.loads(match.strip())
            t_name = obj.get('name') or obj.get('tool')
            if isinstance(obj, dict) and t_name in known_tools:
                calls.append({
                    'id': f'call_{uuid.uuid4().hex[:8]}',
                    'type': 'function',
                    'function': {
                        'name': str(t_name),
                        'arguments': json.dumps(obj.get('arguments') or obj.get('parameters') or {}),
                    }
                })
        except Exception:
            continue
    return calls


def _extract_http_error(resp):
    """Extract a clear human-readable error message from an OpenAI-compatible HTTP error response."""
    try:
        err_json = resp.json()
        if isinstance(err_json, dict):
            err_obj = err_json.get('error')
            if isinstance(err_obj, dict) and err_obj.get('message'):
                return f"HTTP {resp.status_code}: {err_obj['message']}"
            if isinstance(err_obj, str) and err_obj.strip():
                return f"HTTP {resp.status_code}: {err_obj.strip()}"
            if err_json.get('message'):
                return f"HTTP {resp.status_code}: {err_json['message']}"
    except Exception:
        pass
    snippet = (resp.text or '').strip()[:260]
    return f"HTTP {resp.status_code}: {snippet}" if snippet else f"HTTP {resp.status_code} from AI server"


# ============ AI Auto-Sort Tiebreaker ============

def classify_console_with_ai(
    ai_settings,
    filename,
    console_config,
    member_names=None,
    item_title='',
    item_identifier='',
):
    """Ask the configured LLM to classify an ambiguous download when binary headers & regex couldn't decide.
    Returns `(console_key_or_None, reason_string)` and fails safely if the LLM server is unavailable.
    """
    cfg = merge_ai_settings(ai_settings)
    if not cfg['enabled'] or not cfg['auto_sort_fallback'] or not cfg['model']:
        return None, ''

    valid_keys = sorted(console_config.keys())
    console_guide = ', '.join(f"{k} ({console_config[k]['name']})" for k in valid_keys)
    members_preview = ', '.join((member_names or [])[:15]) or '(none)'

    prompt = (
        "Classify which single video game console this downloaded file belongs to.\n"
        f"Valid console keys: {console_guide}\n\n"
        f"Filename: {filename}\n"
        f"Archive item title: {item_title or '(unknown)'}\n"
        f"Archive identifier: {item_identifier or '(unknown)'}\n"
        f"Files inside archive: {members_preview}\n\n"
        'Respond ONLY with JSON: {"console": "<valid_key_or_unspecified>", "reason": "<short reason>"}. '
        'If unsure or it does not match a single console, return "unspecified".'
    )

    try:
        resp = requests.post(
            f"{cfg['base_url']}/chat/completions",
            headers=_build_headers(cfg['api_key']),
            json={
                'model': cfg['model'],
                'messages': [
                    {'role': 'system', 'content': 'You are a strict retro & Xbox game file classifier. Reply with JSON only.'},
                    {'role': 'user', 'content': prompt},
                ],
                'temperature': 0.0,
                'max_tokens': 120,
            },
            timeout=min(30, cfg['timeout']),
        )
        resp.raise_for_status()
        content = strip_thinking_tags(resp.json()['choices'][0]['message'].get('content', ''))
        m = re.search(r'\{[^{}]*\}', content, flags=re.DOTALL)
        if not m:
            return None, ''
        parsed = json.loads(m.group(0))
        chosen = str(parsed.get('console', '')).strip()
        reason = str(parsed.get('reason', '')).strip()[:80]
        if chosen in console_config:
            return chosen, f"AI classified ({reason})" if reason else 'AI classified'
    except Exception as exc:
        logger.debug(f'AI Auto-Sort tiebreaker skipped ({exc})')
    return None, ''


# ============ Tool Definitions for the 360Central AI Agent ============

AGENT_TOOLS = [
    {
        'type': 'function',
        'function': {
            'name': 'list_supported_consoles',
            'description': 'Return the list of valid console keys, display names, readable extensions, and mapped folders in 360Central.',
            'parameters': {'type': 'object', 'properties': {}, 'required': []},
        },
    },
    {
        'type': 'function',
        'function': {
            'name': 'get_library_summary',
            'description': "Inspect the user's currently installed library: counts per console, total size, drive free space, and optionally search installed game titles.",
            'parameters': {
                'type': 'object',
                'properties': {
                    'console': {'type': 'string', 'description': 'Console key (e.g. "n64", "ps1", "xbox360", "gba") or "all".'},
                    'query': {'type': 'string', 'description': 'Optional title filter.'},
                },
                'required': [],
            },
        },
    },
    {
        'type': 'function',
        'function': {
            'name': 'search_archive',
            'description': (
                'Search Internet Archive for games or ROM packs using flexible keywords, exclusions, and sort order. '
                'Returns pack/item `title`, `description`, `creator`, `identifier`, `size`, `downloads`, and `is_pack` '
                'so you can evaluate whether each pack or item is actually relevant to the user request.'
            ),
            'parameters': {
                'type': 'object',
                'properties': {
                    'query': {'type': 'string', 'description': 'Primary search query text (can be empty if console or keywords are set).'},
                    'keywords': {
                        'type': 'array',
                        'items': {'type': 'string'},
                        'description': 'Additional or alternative keywords/phrases (e.g. ["No-Intro", "USA", "Redump"] or ["mario", "zelda", "metroid"]).',
                    },
                    'keyword_mode': {
                        'type': 'string',
                        'enum': ['any', 'all'],
                        'description': 'How to combine `keywords`: "any" (OR, broader) or "all" (AND, stricter). Default "any".',
                    },
                    'exclude_keywords': {
                        'type': 'array',
                        'items': {'type': 'string'},
                        'description': 'Words to exclude from titles (e.g. ["soundtrack", "manual", "magazine", "demo"]).',
                    },
                    'console': {'type': 'string', 'description': 'Console key (e.g. "n64", "ps1", "xbox360", "gba") or "all".'},
                    'search_type': {
                        'type': 'string',
                        'enum': ['all', 'games', 'packs', 'dlc', 'compat', 'tu', 'addons'],
                        'description': 'Filter by games, packs, dlc (DLC/map packs/expansions), compat (Xbox 360 compatibility/HD texture/install packs), tu (Title Updates), addons (all DLC/TU/compat), or all.',
                    },
                    'sort_by': {'type': 'string', 'enum': ['downloads', 'relevance', 'date'], 'description': 'Sort order (default "downloads").'},
                    'page': {'type': 'integer', 'description': 'Results page (starts at 1).'},
                    'limit': {'type': 'integer', 'description': 'Max results (1-25).'},
                },
                'required': [],
            },
        },
    },
    {
        'type': 'function',
        'function': {
            'name': 'inspect_archive_files',
            'description': (
                'List playable files, clean file titles, and sizes inside a specific Internet Archive item/pack. '
                'Returns the pack title, description, individual file titles, and flags any `browsable_pack` archives '
                '(e.g. `.zip` ROM packs) whose internal games can be opened individually via `browse_archive_pack` '
                'or automatically when `browse_packs` is true.'
            ),
            'parameters': {
                'type': 'object',
                'properties': {
                    'identifier': {'type': 'string', 'description': 'Internet Archive item identifier.'},
                    'console': {'type': 'string', 'description': 'Console key or "all".'},
                    'filter_q': {'type': 'string', 'description': 'Optional single substring filter for filenames.'},
                    'keywords': {
                        'type': 'array',
                        'items': {'type': 'string'},
                        'description': 'Optional list of game titles or keywords (punctuation-tolerant matching — e.g. ["Super Mario 64", "Zelda: Ocarina of Time", "GoldenEye 007"]). Ideal for finding specific titles inside a pack.',
                    },
                    'exclude_keywords': {
                        'type': 'array',
                        'items': {'type': 'string'},
                        'description': 'Optional list of words to skip in filenames (e.g. ["beta", "proto", "demo", "japan"]).',
                    },
                    'browse_packs': {
                        'type': 'boolean',
                        'description': 'If true, automatically open large browsable pack archives (like `.zip` ROM sets) inside the item to list individual games inside them.',
                    },
                    'one_per_game': {
                        'type': 'boolean',
                        'description': 'Collapse regional/revision duplicates into the single best clean copy per game (default true when keywords are given).',
                    },
                    'prefer_region': {
                        'type': 'string',
                        'enum': ['USA', 'Europe', 'Japan', 'World'],
                        'description': 'Preferred release region when deduplicating or sorting (default "USA").',
                    },
                    'limit': {'type': 'integer', 'description': 'Max files to return (default 40, max 100).'},
                },
                'required': ['identifier'],
            },
        },
    },
    {
        'type': 'function',
        'function': {
            'name': 'browse_archive_pack',
            'description': (
                'Open a specific `.zip` (or other browsable) ROM pack file inside an Internet Archive item using '
                'Internet Archive remote View Contents — WITHOUT downloading the whole pack. Supports server-side '
                'filtering (`filter_q`, `keywords`, `exclude_keywords`), pagination (`page`), and a high-density '
                '`compact=true` mode that lists up to 300 titles per page so you can scan an entire pack catalog '
                'for genre/quality picks. Returns downloadable paths (or `archive_prefix` + inner paths in compact mode) '
                'ready for `queue_downloads`.'
            ),
            'parameters': {
                'type': 'object',
                'properties': {
                    'identifier': {'type': 'string', 'description': 'Internet Archive item identifier.'},
                    'archive': {'type': 'string', 'description': 'Exact archive filename inside the item (e.g. "n64.zip" or "roms/SNES.zip").'},
                    'console': {'type': 'string', 'description': 'Console key (e.g. "n64", "ps1", "gba") or "all".'},
                    'filter_q': {'type': 'string', 'description': 'Optional substring filter for game names inside the pack (e.g. "mario", "goldeneye").'},
                    'keywords': {
                        'type': 'array',
                        'items': {'type': 'string'},
                        'description': 'Optional list of specific game titles or keywords to match inside the pack (punctuation-tolerant — e.g. ["Super Mario 64", "Zelda: Ocarina of Time", "Banjo-Kazooie"]).',
                    },
                    'exclude_keywords': {
                        'type': 'array',
                        'items': {'type': 'string'},
                        'description': 'Optional words to exclude from inner filenames (e.g. ["japan", "beta", "demo", "proto"]).',
                    },
                    'page': {'type': 'integer', 'description': 'Page number for browsing large packs (starts at 1).'},
                    'compact': {
                        'type': 'boolean',
                        'description': 'If true, returns a compact title list (up to 300 unique games/page) ideal for scanning a whole pack catalog by genre or popularity. Prefix each inner filename with `archive_prefix` when passing to `queue_downloads`.',
                    },
                    'one_per_game': {
                        'type': 'boolean',
                        'description': 'Collapse regional/revision/beta duplicates into the single cleanest copy per unique game (default true when compact=true or keywords are set).',
                    },
                    'prefer_region': {
                        'type': 'string',
                        'enum': ['USA', 'Europe', 'Japan', 'World'],
                        'description': 'Preferred release region when deduplicating (default "USA").',
                    },
                    'limit': {'type': 'integer', 'description': 'Max matching inner files per page (default 60, or 250 when compact=true; max 150 detailed / 300 compact).'},
                },
                'required': ['identifier', 'archive'],
            },
        },
    },
    {
        'type': 'function',
        'function': {
            'name': 'find_specific_games',
            'description': (
                'BEST TOOL for finding and/or downloading specific game titles OR a curated set of N popular/genre games '
                '(e.g. "get me 20 popular N64 games", "download these 15 SNES RPGs", or "find GoldenEye, Mario 64, and Ocarina of Time"). '
                'Pass the exact list of `titles` you want (up to 60). It sweeps top Internet Archive ROM packs, automatically opens '
                'browsable `.zip` ROM packs remotely to pull individual games, falls back to targeted per-title searches for any missing '
                'games, picks the single cleanest compatible copy per title (plus multi-disc companions), skips already-installed games, '
                'stores the exact result under a `plan_id`, and optionally queues downloads immediately when `auto_queue=true`.'
            ),
            'parameters': {
                'type': 'object',
                'properties': {
                    'console': {'type': 'string', 'description': 'Target console key (e.g. "n64", "ps1", "gba", "snes", "nes", "xbox360", "xbox_og").'},
                    'titles': {
                        'type': 'array',
                        'items': {'type': 'string'},
                        'description': 'Exact list of game titles to locate (1 to 60 titles, e.g. ["Super Mario 64", "Legend of Zelda: Ocarina of Time", "GoldenEye 007", ...]).',
                    },
                    'prefer_region': {
                        'type': 'string',
                        'enum': ['USA', 'Europe', 'Japan', 'World'],
                        'description': 'Preferred release region (default "USA").',
                    },
                    'skip_installed': {'type': 'boolean', 'description': 'Skip titles already installed in the library (default true).'},
                    'auto_queue': {'type': 'boolean', 'description': 'If true, immediately queue ONLY the exact matched titles for download.'},
                },
                'required': ['console', 'titles'],
            },
        },
    },
    {
        'type': 'function',
        'function': {
            'name': 'collect_games_by_budget',
            'description': (
                'ONLY for open-ended bulk storage-budget requests (e.g. "fill 50GB with popular N64 games" or '
                '"download 10GB of GBA games"). DO NOT use this tool when the user asks for specific game titles, '
                'a specific list of N titles (e.g. 20 specific games), or asks you to hand-pick specific games — '
                'for those, use `search_archive` + `inspect_archive_files` / `browse_archive_pack` and pass ONLY '
                'the exact chosen files to `queue_downloads`. '
                'Collects playable games up to `max_total_gb`, skips non-game items and duplicates, stores the plan '
                'under `plan_id`, and optionally queues downloads if `auto_queue` is true.'
            ),
            'parameters': {
                'type': 'object',
                'properties': {
                    'console': {'type': 'string', 'description': 'Target console key (e.g. "n64", "ps1", "gba", "snes", "xbox360", "xbox_og").'},
                    'max_total_gb': {'type': 'number', 'description': 'Target size budget in gigabytes (e.g. 10, 50, 100).'},
                    'query': {'type': 'string', 'description': 'Optional broad topic/region query (e.g. "usa", "no-intro", "redump").'},
                    'keywords': {
                        'type': 'array',
                        'items': {'type': 'string'},
                        'description': 'Optional filter terms if narrowing a bulk budget fill (only matching files will be collected when title keywords are provided).',
                    },
                    'exclude_keywords': {
                        'type': 'array',
                        'items': {'type': 'string'},
                        'description': 'Optional words to exclude from pack/file titles (e.g. ["japan", "beta", "demo", "sports"]).',
                    },
                    'max_files': {'type': 'integer', 'description': 'Optional max number of files to collect (default 400).'},
                    'skip_installed': {'type': 'boolean', 'description': "Skip games already present in the user's library (default true)."},
                    'auto_queue': {'type': 'boolean', 'description': 'If true, immediately start downloading the collected games into the library.'},
                },
                'required': ['console', 'max_total_gb'],
            },
        },
    },
    {
        'type': 'function',
        'function': {
            'name': 'queue_downloads',
            'description': (
                "Start downloading files into 360Central's live download & processing queue (with FAT32 staging, GOD conversion, "
                "and flat Salvia ROM placement). Pass `plan_id` from `collect_games_by_budget` OR explicit `items`."
            ),
            'parameters': {
                'type': 'object',
                'properties': {
                    'plan_id': {'type': 'string', 'description': 'Plan ID returned by collect_games_by_budget.'},
                    'items': {
                        'type': 'array',
                        'description': 'Explicit list of files to download (when not using plan_id).',
                        'items': {
                            'type': 'object',
                            'properties': {
                                'identifier': {'type': 'string'},
                                'filename': {'type': 'string', 'description': 'Top-level filename OR inner pack path returned by browse_archive_pack (e.g. "n64.zip/Super Mario 64 (USA).z64").'},
                                'item_title': {'type': 'string'},
                                'size': {'type': 'integer', 'description': 'Optional known byte size from inspect_archive_files or browse_archive_pack.'},
                            },
                            'required': ['identifier', 'filename'],
                        },
                    },
                    'target_mode': {'type': 'string', 'description': '"auto", "downloads", or a console key like "n64", "gba", "ps1", "xbox360".'},
                },
                'required': [],
            },
        },
    },
    {
        'type': 'function',
        'function': {
            'name': 'inspect_unsorted_folders',
            'description': 'List files and their titles sitting in the Downloads folder, the LargeFiles ("too large") folder, and Other folder.',
            'parameters': {'type': 'object', 'properties': {}, 'required': []},
        },
    },
    {
        'type': 'function',
        'function': {
            'name': 'sort_unsorted_folders',
            'description': (
                'Sort and install files from the Downloads folder and/or LargeFiles ("too large") folder directly into the '
                'correct final library folders (flat game files inside Salvia console folders like psx/ and n64/, GOD in Games Xbox360, '
                'default.xbe folders in Games Xbox) using deep binary header + nested folder/zip inspection and optional AI tiebreaking.'
            ),
            'parameters': {
                'type': 'object',
                'properties': {
                    'folders': {
                        'type': 'array',
                        'items': {'type': 'string', 'enum': ['downloads', 'large_files', 'other']},
                        'description': 'Which folders to sort (default: ["downloads", "large_files"]).',
                    },
                    'dry_run': {'type': 'boolean', 'description': 'If true, only preview detected destinations without moving/converting files.'},
                    'use_ai_tiebreaker': {'type': 'boolean', 'description': 'If true, use the AI model to classify ambiguous filenames/archives.'},
                    'filename_filter': {'type': 'string', 'description': 'Optional substring filter to sort only matching filenames.'},
                },
                'required': [],
            },
        },
    },
    {
        'type': 'function',
        'function': {
            'name': 'audit_console_folder',
            'description': (
                'Inspect a specific console folder (e.g. "ps1", "n64", "gba", "snes") or "all" Salvia console folders for '
                'duplicate games, wrong/unreadable files (unsupported extensions, corrupt zips, broken .cue sheets, or games '
                'belonging to a different console), and stray game subfolders inside console folders.'
            ),
            'parameters': {
                'type': 'object',
                'properties': {
                    'console': {'type': 'string', 'description': 'Console key/name (e.g. "ps1", "n64", "gba") or "all" to audit every Salvia folder.'},
                },
                'required': [],
            },
        },
    },
    {
        'type': 'function',
        'function': {
            'name': 'cleanup_console_folder',
            'description': (
                'Clean up a specific console folder (or "all" Salvia console folders): flatten stray game subfolders so game files '
                'sit directly inside the console folder (fixing .cue paths), extract archives that hold valid games for non-zip cores '
                '(like a .zip inside psx/), relocate valid games belonging to another console (optional), remove wrong/junk files, '
                'and remove duplicate copies while keeping the best region/format version.'
            ),
            'parameters': {
                'type': 'object',
                'properties': {
                    'console': {'type': 'string', 'description': 'Console key/name (e.g. "ps1", "n64", "gba") or "all" to clean every Salvia folder.'},
                    'remove_duplicates': {'type': 'boolean', 'description': 'Remove duplicate copies of the same game while keeping the best version (default true).'},
                    'remove_wrong_files': {'type': 'boolean', 'description': 'Delete unreadable/wrong/junk files that cannot be relocated or extracted (default true).'},
                    'relocate_misplaced': {'type': 'boolean', 'description': 'Move valid games belonging to a different console to their proper folder instead of deleting them (default true).'},
                    'flatten_subfolders': {'type': 'boolean', 'description': 'Move playable files out of stray subfolders directly into the flat console folder and remove empty subfolders (default true).'},
                    'dry_run': {'type': 'boolean', 'description': 'If true, preview what would be cleaned without modifying or deleting anything.'},
                },
                'required': [],
            },
        },
    },
    {
        'type': 'function',
        'function': {
            'name': 'delete_unsorted_files',
            'description': (
                'Delete specific wrong, corrupted, or unwanted files/archives sitting inside the Downloads, '
                'LargeFiles ("too large"), or Other folders (strictly restricted to unsorted folders — never deletes installed library games).'
            ),
            'parameters': {
                'type': 'object',
                'properties': {
                    'filenames': {
                        'type': 'array',
                        'items': {'type': 'string'},
                        'description': 'Exact filenames (as returned by inspect_unsorted_folders) to delete.',
                    },
                    'folders': {
                        'type': 'array',
                        'items': {'type': 'string', 'enum': ['downloads', 'large_files', 'other']},
                        'description': 'Which unsorted folders to look in (default: ["downloads", "large_files"]).',
                    },
                },
                'required': ['filenames'],
            },
        },
    },
    {
        'type': 'function',
        'function': {
            'name': 'find_xbox360_addons',
            'description': (
                'Find Xbox 360 Title Updates (from XboxUnity + Internet Archive), Compatibility Packs / HD Content Packs, '
                'and DLCs / Expansions for a native Xbox 360 game. Can optionally install the latest verified XboxUnity '
                'Title Update straight to Content/0000000000000000/<TitleID>/000B0000/.'
            ),
            'parameters': {
                'type': 'object',
                'properties': {
                    'game_title': {'type': 'string', 'description': 'Xbox 360 game name (e.g. "Halo 3", "Grand Theft Auto V", "Battlefield 3").'},
                    'title_id': {'type': 'string', 'description': 'Optional 8-hex Xbox 360 Title ID (auto-resolved from library if omitted).'},
                    'addon_types': {
                        'type': 'array',
                        'items': {'type': 'string', 'enum': ['tu', 'compat', 'dlc']},
                        'description': 'Which add-on categories to fetch (default: ["tu", "compat", "dlc"]).',
                    },
                    'install_latest_tu': {
                        'type': 'boolean',
                        'description': 'If true and a verified XboxUnity Title Update is found for the game Title ID, install it immediately.',
                    },
                },
                'required': ['game_title'],
            },
        },
    },
    {
        'type': 'function',
        'function': {
            'name': 'get_queue_status',
            'description': 'Check the current download queue: active, queued, paused, completed, and failed downloads (including any wrong-file warnings).',
            'parameters': {'type': 'object', 'properties': {}, 'required': []},
        },
    },
]

SYSTEM_PROMPT = """You are the built-in AI Assistant inside 360Central, a local manager for Xbox 360 (GOD), Original Xbox, and Salvia 360 retro ROM libraries.

You are a full conversational assistant with direct tools to search Internet Archive with multiple keyword strategies, inspect pack/file titles and extensions, collect games up to a size budget, queue live downloads, check the download queue, sort unsorted folders, audit/clean console folders, and delete bad files from unsorted folders.

CONVERSATION VS. TOOL USE:
- Answer general questions, retro gaming / Xbox 360 / Aurora / Salvia 360 explanations, game recommendations, troubleshooting advice, and conversational follow-ups directly in natural language without forcing unnecessary tool calls.
- Whenever a request involves checking the user's actual library, download queue, or folders, OR searching Internet Archive, inspecting files, collecting/downloading games, sorting unsorted folders, or auditing/cleaning console folders, ALWAYS call the appropriate tools rather than guessing.

CRITICAL PRE-DOWNLOAD FILE & TYPE VERIFICATION RULES:
- ALWAYS inspect file names, extensions, and pack titles BEFORE calling `queue_downloads`. Never blindly download files from a search result without checking `inspect_archive_files` (or using `collect_games_by_budget`, which enforces these checks automatically).
- Verify EVERY filename and extension against the target console's `console_readable_extensions` returned by `inspect_archive_files` (or `list_supported_consoles`):
  * Check for `compatible: true` on each file in `inspect_archive_files` and skip any file with `compatible: false` or a compatibility warning.
  * NEVER queue unsupported ROM formats (for example, NEVER queue `.v64` for `n64` — N64 only reads `.z64`, `.n64`, or `.zip` containing `.z64`/`.n64`; never queue `.nds`, `.3ds`, `.cia`, `.nsp`, `.xci`, `.rvz`, `.wbfs`, `.gcz` since Salvia/360 cannot run them).
  * NEVER queue non-game extras (soundtracks/OSTs, `.mp3`/`.flac`, manuals/magazines/`.pdf`, boxart/covers/`.jpg`/`.png`, videos/trailers, BIOS/firmware packs, `.exe`/`.dmg` installers) unless the user specifically asked for them.
  * Watch out for `.zip`/`.7z` traps: examine the pack title, description, AND individual `.zip` filenames (e.g. skip `Game.v64.zip`, `Game (PS2).zip`, `Game (GBA).zip`, or mixed-console packs when the user asked for N64 or PS1). Prefer clean, clearly named single-console files or verified No-Intro/Redump sets for that exact system.
- IF A WRONG-TYPE ZIP OR BAD ARCHIVE STILL GETS DOWNLOADED:
  * 360Central's post-download validator automatically deletes archives that contain wrong file types for the target console.
  * If any wrong-type zip or incompatible files remain in a console folder, IMMEDIATELY call `cleanup_console_folder(console=..., remove_wrong_files=true, remove_duplicates=true)` to delete those wrong files.
  * If wrong-type zips or junk files are sitting in `Downloads` or `LargeFiles`, call `delete_unsorted_files` to remove them cleanly.

CHOOSING THE RIGHT SEARCH & DOWNLOAD WORKFLOW:
- SPECIFIC TITLES OR CURATED COUNTS OF POPULAR / GENRE GAMES (e.g. "get me 20 popular N64 games", "download these 20 specific games", "find the 15 best PS1 RPGs and download them", or "get me GoldenEye, Mario 64, and Ocarina of Time"):
  * PREFERRED TOOL: Call `find_specific_games(console=..., titles=[...], prefer_region="USA", skip_installed=true, auto_queue=true/false)`!
    - If the user asked for "20 popular N64 games" or "15 best SNES RPGs" without naming them, choose the exact 20 (or 15) iconic, genuinely popular titles for that console yourself and pass them in `titles` to `find_specific_games`!
    - If the user gave a specific list of titles, pass their exact titles in `titles`.
    - Set `auto_queue=true` when the user asked to download/get/add them to the library, or `auto_queue=false` if they only asked to list/check availability first.
    - `find_specific_games` automatically sweeps ROM packs, opens browsable `.zip` packs remotely for individual games, runs targeted searches for missing titles, verifies format compatibility, skips duplicates/betas/already-installed games, and queues ONLY those exact titles.
    - Report clearly which titles were found & queued, any already installed, and any not found. (If a few requested titles weren't found and the user asked for a count like "20 popular games", you can call `find_specific_games` once more with a few backup iconic titles to top up to 20!)
  * NEVER use `collect_games_by_budget` for specific titles or a specific count of games — `collect_games_by_budget` is ONLY for open-ended GB-budget bulk fills.
- BROWSING / EXPLORING A SPECIFIC PACK (e.g. "what's inside this pack?" or "let me pick from a pack"):
  * Call `search_archive` -> `inspect_archive_files` / `browse_archive_pack(compact=true, one_per_game=true, page=1, limit=250)` (advancing `page=2, 3...` if `has_more` is true) to inspect unique clean titles, then pass exact chosen files (`archive_prefix + inner_path`) to `queue_downloads`.
- OPEN-ENDED STORAGE-BUDGET BULK REQUESTS (e.g. "find 100GB of popular N64 games and add them to my library"):
  * Use `collect_games_by_budget` (`auto_queue=true` when asked to add/download; `auto_queue=false` if only asked to list). Report exact counts and GB honestly if the available library is smaller than requested.
- XBOX 360 DLCs, COMPATIBILITY PACKS & TITLE UPDATES (e.g. "get me the Halo 3 DLCs and Title Update", "find GTA V compatibility packs", or when installing a native Xbox 360 game):
  * ALWAYS call `find_xbox360_addons(game_title=..., addon_types=["tu", "compat", "dlc"], install_latest_tu=true/false)`!
  * Use `search_archive(console="xbox360", search_type="dlc"|"compat"|"tu"|"addons")` + `inspect_archive_files` to pick exact DLC or Compatibility Pack files and enqueue them with `queue_downloads` (360Central automatically places STFS `00000002` DLCs and `000B0000` TUs into the exact Xbox 360 `Content/0000000000000000/<TitleID>/` folder).
  * Whenever you install a native Xbox 360 game, proactively check or offer to fetch its Title Updates, Compatibility Packs, and DLCs so the user gets the full experience.

OTHER GUIDELINES:
- Always call tools rather than guessing file names, pack contents, sizes, or library contents.
- Search with different keywords when helpful: use `search_archive`'s `keywords`, `keyword_mode` ("any"/"all"), `exclude_keywords`, and `sort_by` ("downloads"/"relevance"/"date"), or run follow-up searches with alternative terms ("No-Intro", "Redump", "USA", "1G1R", franchise names).
- Folder layout rule: Salvia emulator folders (`psx/`, `n64/`, `gba/`, `snes/`, etc.) store game files FLAT directly inside the console folder (no extra game subfolders).
- Sorting unsorted folders (`Downloads` / `LargeFiles`): call `sort_unsorted_folders` (defaulting to `folders=["downloads", "large_files"]`).
- Auditing/cleaning folders for duplicates, wrong files, or stray subfolders: call `audit_console_folder` or `cleanup_console_folder`.
- Keep final answers concise, concrete, and accurate."""


def _stream_chat_completion(chat_url, headers, payload, timeout, cancel_event=None, on_stream=None, allow_tool_choice_retry=False):
    """Execute an OpenAI-compatible `/chat/completions` call with live SSE streaming (`stream: True`).
    Gracefully handles reasoning_content, inline `<think>` blocks, streamed `tool_calls`, immediate
    cancellation mid-stream, and fallback to non-streaming JSON if the server doesn't stream."""
    stream_payload = dict(payload)
    stream_payload['stream'] = True

    resp = requests.post(chat_url, headers=headers, json=stream_payload, timeout=timeout, stream=True)
    if resp.status_code in (400, 422) and allow_tool_choice_retry and 'tool_choice' in stream_payload:
        resp.close()
        stream_payload.pop('tool_choice', None)
        resp = requests.post(chat_url, headers=headers, json=stream_payload, timeout=timeout, stream=True)
    if resp.status_code in (400, 422):
        # Fallback if a custom server rejects stream=True with tools
        resp.close()
        non_stream = dict(stream_payload)
        non_stream['stream'] = False
        with requests.post(chat_url, headers=headers, json=non_stream, timeout=timeout) as ns_resp:
            if not ns_resp.ok:
                raise RuntimeError(_extract_http_error(ns_resp))
            try:
                ns_data = ns_resp.json()
            except ValueError as exc:
                raise RuntimeError(f'AI server returned invalid JSON: {exc}')
            return _parse_non_stream_choice(ns_data, on_stream=on_stream)

    if not resp.ok:
        err_msg = _extract_http_error(resp)
        resp.close()
        raise RuntimeError(err_msg)

    ctype = (resp.headers.get('Content-Type') or '').lower()
    if 'application/json' in ctype and 'event-stream' not in ctype:
        try:
            data = resp.json()
        finally:
            resp.close()
        return _parse_non_stream_choice(data, on_stream=on_stream)

    raw_content_parts = []
    reasoning_parts = []
    tool_calls_by_idx = {}
    last_emit_ts = 0.0

    try:
        for raw_line in resp.iter_lines(decode_unicode=True):
            if cancel_event and cancel_event.is_set():
                raise InterruptedError('Cancelled by user')
            if not raw_line:
                continue
            line = raw_line.strip()
            if not line or line.startswith(':'):
                continue
            if line.startswith('data:'):
                data_str = line[5:].strip()
            else:
                continue
            if data_str == '[DONE]':
                break
            try:
                chunk = json.loads(data_str)
            except json.JSONDecodeError:
                continue

            choices = chunk.get('choices') or []
            if not choices:
                continue
            delta = choices[0].get('delta') or choices[0].get('message') or {}
            if not isinstance(delta, dict):
                continue

            changed = False
            r_piece = delta.get('reasoning_content') or delta.get('reasoning')
            if isinstance(r_piece, str) and r_piece:
                reasoning_parts.append(r_piece)
                changed = True

            c_piece = delta.get('content')
            if isinstance(c_piece, str) and c_piece:
                raw_content_parts.append(c_piece)
                changed = True

            tc_deltas = delta.get('tool_calls')
            if isinstance(tc_deltas, list):
                for tcd in tc_deltas:
                    if not isinstance(tcd, dict):
                        continue
                    raw_idx = tcd.get('index')
                    if isinstance(raw_idx, int):
                        idx = raw_idx
                    elif tcd.get('id'):
                        idx = len(tool_calls_by_idx)
                    elif tool_calls_by_idx:
                        idx = max(tool_calls_by_idx.keys())
                    else:
                        idx = 0
                    slot = tool_calls_by_idx.setdefault(idx, {
                        'id': '',
                        'type': 'function',
                        'function': {'name': '', 'arguments': ''},
                    })
                    if tcd.get('id'):
                        slot['id'] = str(tcd['id'])
                    if tcd.get('type'):
                        slot['type'] = str(tcd['type'])
                    fn = tcd.get('function') or {}
                    if isinstance(fn, dict):
                        if fn.get('name'):
                            slot['function']['name'] += str(fn['name'])
                        if fn.get('arguments') is not None:
                            arg_chunk = fn['arguments']
                            if isinstance(arg_chunk, (dict, list)):
                                slot['function']['arguments'] += json.dumps(arg_chunk, ensure_ascii=False)
                            else:
                                slot['function']['arguments'] += str(arg_chunk)

            if changed and on_stream:
                now = time.monotonic()
                if (now - last_emit_ts) >= 0.035:
                    last_emit_ts = now
                    raw_so_far = ''.join(raw_content_parts)
                    inline_think, visible = split_thinking_and_content(raw_so_far)
                    ext_reason = ''.join(reasoning_parts).strip()
                    combined_reason = '\n\n'.join(p for p in (ext_reason, inline_think) if p)
                    # Suppress streaming visible prose if tool calls have already started on this turn
                    on_stream('' if tool_calls_by_idx else visible, combined_reason)
    finally:
        resp.close()

    raw_content = ''.join(raw_content_parts)
    inline_think, visible_final = split_thinking_and_content(raw_content)
    ext_reason = ''.join(reasoning_parts).strip()
    combined_reason = '\n\n'.join(p for p in (ext_reason, inline_think) if p)

    assembled_calls = []
    for idx in sorted(tool_calls_by_idx.keys()):
        slot = tool_calls_by_idx[idx]
        if slot['function']['name']:
            if not slot['id']:
                slot['id'] = f'call_{uuid.uuid4().hex[:8]}'
            assembled_calls.append(slot)

    if on_stream:
        on_stream('' if assembled_calls else visible_final, combined_reason)

    return {
        'raw_content': raw_content,
        'visible_content': visible_final,
        'reasoning': combined_reason,
        'tool_calls': assembled_calls,
    }


def _parse_non_stream_choice(data, on_stream=None):
    choices = data.get('choices') or []
    if not choices:
        raise RuntimeError('AI server returned no response choices.')
    assistant_msg = choices[0].get('message') or {}
    raw_content = assistant_msg.get('content') or ''
    ext_reason = str(assistant_msg.get('reasoning_content') or assistant_msg.get('reasoning') or '').strip()
    tool_calls = assistant_msg.get('tool_calls') or []
    inline_think, visible_final = split_thinking_and_content(raw_content)
    combined_reason = '\n\n'.join(p for p in (ext_reason, inline_think) if p)
    if on_stream:
        on_stream('' if tool_calls else visible_final, combined_reason)
    return {
        'raw_content': raw_content,
        'visible_content': visible_final,
        'reasoning': combined_reason,
        'tool_calls': tool_calls,
    }


def run_ai_agent(
    user_prompt,
    ai_settings,
    tool_handlers,
    history_messages=None,
    shared_plans=None,
    on_event=None,
    cancel_event=None,
):
    """Run a bounded OpenAI-compatible streaming tool-calling loop for 360Central.

    `tool_handlers` maps each tool name in `AGENT_TOOLS` to a callable accepting `(args_dict, run_ctx)`.
    Returns a dict with `reply`, `reasoning`, `steps`, `download_task_ids`, `sorted_count`, and `library_changed`.
    """
    cfg = merge_ai_settings(ai_settings)
    if not cfg['enabled']:
        raise RuntimeError('AI Assistant is disabled. Enable it under Profile -> AI Settings.')
    if not cfg['model']:
        raise RuntimeError('No AI model selected. Open Profile -> AI Settings, click "Test & Load Models", and pick a model.')

    def _emit(kind, message, detail=None):
        if on_event:
            on_event(kind, message, detail)

    run_ctx = {
        'plans': shared_plans if isinstance(shared_plans, dict) else {},
        'download_task_ids': [],
        'sorted_count': 0,
        'library_changed': False,
        'cancel_event': cancel_event,
        'emit': _emit,
    }

    messages = [{'role': 'system', 'content': SYSTEM_PROMPT}]
    if isinstance(history_messages, list):
        for msg in history_messages[-20:]:
            role = msg.get('role')
            content = str(msg.get('content', '')).strip()
            if role in ('user', 'assistant') and content:
                messages.append({'role': role, 'content': content[:4000]})
    messages.append({'role': 'user', 'content': user_prompt})

    steps_log = []
    reasoning_history = []
    max_steps = cfg['max_steps']
    chat_url = f"{cfg['base_url']}/chat/completions"
    headers = _build_headers(cfg['api_key'])

    def _combined_reasoning(current_step_reason=''):
        parts = list(reasoning_history)
        if current_step_reason:
            parts.append(current_step_reason)
        return '\n\n---\n\n'.join(p for p in parts if p)

    final_reply = ''
    for step_idx in range(max_steps):
        if cancel_event and cancel_event.is_set():
            raise InterruptedError('Cancelled by user')

        _emit('thinking', f'Thinking (step {step_idx + 1}/{max_steps})...')
        payload = {
            'model': cfg['model'],
            'messages': messages,
            'tools': AGENT_TOOLS,
            'tool_choice': 'auto',
            'temperature': cfg['temperature'],
        }

        def _on_step_stream(visible_text, step_reason):
            _emit('stream', 'Responding...' if visible_text else f'Thinking (step {step_idx + 1}/{max_steps})...', {
                'content': visible_text,
                'reasoning': _combined_reasoning(step_reason),
            })

        turn = _stream_chat_completion(
            chat_url,
            headers,
            payload,
            timeout=cfg['timeout'],
            cancel_event=cancel_event,
            on_stream=_on_step_stream,
            allow_tool_choice_retry=(step_idx == 0),
        )

        raw_content = turn['raw_content']
        tool_calls = turn['tool_calls']
        if turn['reasoning']:
            reasoning_history.append(turn['reasoning'])

        if not tool_calls and raw_content:
            tool_calls = _parse_fallback_tool_calls(raw_content)

        if not tool_calls:
            final_reply = turn['visible_content'] or strip_thinking_tags(raw_content) or 'Done.'
            break

        # Clear any partial pre-tool visible prose before running tools
        _emit('stream', 'Preparing tool calls...', {
            'content': '',
            'reasoning': _combined_reasoning(),
        })

        messages.append({
            'role': 'assistant',
            'content': raw_content or None,
            'tool_calls': tool_calls,
        })

        for tc in tool_calls:
            if cancel_event and cancel_event.is_set():
                raise InterruptedError('Cancelled by user')

            tc_id = tc.get('id') or f'call_{uuid.uuid4().hex[:8]}'
            fn_obj = tc.get('function') or {}
            fn_name = str(fn_obj.get('name') or '').strip()
            raw_args = fn_obj.get('arguments')
            arg_parse_err = ''
            if isinstance(raw_args, str):
                try:
                    parsed_args = json.loads(raw_args) if raw_args.strip() else {}
                    if isinstance(parsed_args, str):
                        parsed_args = json.loads(parsed_args)
                    if not isinstance(parsed_args, dict):
                        arg_parse_err = f'Tool `{fn_name}` arguments must be a JSON object.'
                        parsed_args = {}
                except json.JSONDecodeError as exc:
                    arg_parse_err = f'Invalid JSON arguments for tool `{fn_name}`: {exc}'
                    parsed_args = {}
            elif isinstance(raw_args, dict):
                parsed_args = raw_args
            else:
                parsed_args = {}

            _emit('tool', f'Running {fn_name}...', {'tool': fn_name, 'args': parsed_args})
            t0 = time.monotonic()

            handler = tool_handlers.get(fn_name)
            if arg_parse_err:
                tool_result = {'error': arg_parse_err}
            elif not handler:
                tool_result = {'error': f'Unknown tool: {fn_name}'}
            else:
                try:
                    tool_result = handler(parsed_args, run_ctx)
                except InterruptedError:
                    raise
                except Exception as exc:
                    logger.exception(f'AI tool `{fn_name}` failed')
                    tool_result = {'error': str(exc)}

            elapsed_ms = int((time.monotonic() - t0) * 1000)
            steps_log.append({
                'tool': fn_name,
                'args': parsed_args,
                'ok': 'error' not in tool_result,
                'summary': _summarize_tool_result(fn_name, tool_result),
                'elapsed_ms': elapsed_ms,
            })
            _emit('tool_done', steps_log[-1]['summary'], steps_log[-1])

            serialized = json.dumps(tool_result, ensure_ascii=False)
            if len(serialized) > 12000:
                serialized = serialized[:11900] + '... (truncated)'

            messages.append({
                'role': 'tool',
                'tool_call_id': tc_id,
                'name': fn_name,
                'content': serialized,
            })
    else:
        _emit('thinking', 'Summarizing results...')
        messages.append({
            'role': 'user',
            'content': 'Summarize what was accomplished and any next steps concisely.',
        })
        try:
            def _on_sum_stream(visible_text, step_reason):
                _emit('stream', 'Summarizing results...', {
                    'content': visible_text,
                    'reasoning': _combined_reasoning(step_reason),
                })

            sum_turn = _stream_chat_completion(
                chat_url,
                headers,
                {'model': cfg['model'], 'messages': messages, 'temperature': cfg['temperature']},
                timeout=cfg['timeout'],
                cancel_event=cancel_event,
                on_stream=_on_sum_stream,
            )
            if sum_turn['reasoning']:
                reasoning_history.append(sum_turn['reasoning'])
            final_reply = sum_turn['visible_content'] or strip_thinking_tags(sum_turn['raw_content'])
        except InterruptedError:
            raise
        except Exception:
            pass
        if not final_reply:
            final_reply = 'Completed tool steps: ' + '; '.join(s['summary'] for s in steps_log)

    return {
        'reply': final_reply,
        'reasoning': _combined_reasoning(),
        'steps': steps_log,
        'download_task_ids': list(run_ctx['download_task_ids']),
        'sorted_count': run_ctx['sorted_count'],
        'library_changed': bool(run_ctx['library_changed']),
    }


def _summarize_tool_result(fn_name, res):
    if not isinstance(res, dict):
        return f'{fn_name}: done'
    if 'error' in res:
        return f"{fn_name} failed: {res['error']}"
    if fn_name == 'search_archive':
        return f"Found {int(res.get('total') or 0):,} IA results (showing {len(res.get('items') or [])})"
    if fn_name == 'inspect_archive_files':
        inner_note = f" (+{res.get('inner_pack_matches', 0)} inside pack(s))" if res.get('inner_pack_matches') else ''
        return f"Inspected {res.get('identifier', '')}: {res.get('matched_count', 0)} playable files{inner_note}"
    if fn_name == 'browse_archive_pack':
        if not res.get('supported', True):
            return f"Pack {res.get('archive', '')}: remote browse unavailable"
        pg = res.get('page', 1)
        tp = res.get('total_pages', 1)
        pg_note = f" (page {pg}/{tp})" if tp and tp > 1 else ''
        return f"Opened {res.get('archive', '')}{pg_note}: {res.get('matched_count', 0)} matching game(s) of {res.get('total_entries', 0)}"
    if fn_name == 'find_specific_games':
        queued_note = f" & queued task {res['task_id']}" if res.get('task_id') else ''
        miss_cnt = len(res.get('not_found') or [])
        miss_note = f", {miss_cnt} not found" if miss_cnt else ''
        inst_cnt = res.get('already_installed_count', 0)
        inst_note = f", {inst_cnt} already installed" if inst_cnt else ''
        return (
            f"Found {res.get('matched_count', 0)}/{res.get('requested_count', 0)} {res.get('console_name', '')} title(s) "
            f"({res.get('total_size_human', '0 B')}){inst_note}{miss_note}{queued_note}"
        )
    if fn_name == 'collect_games_by_budget':
        queued_note = f" & queued task {res['task_id']}" if res.get('task_id') else ''
        return (
            f"Collected {res.get('selected_count', 0)} {res.get('console_name', '')} files "
            f"({res.get('total_gb', 0)} GB){queued_note}"
        )
    if fn_name == 'queue_downloads':
        return f"Queued {res.get('count', 0)} file(s) for download (task {res.get('task_id', '')})"
    if fn_name == 'inspect_unsorted_folders':
        return f"Found {res.get('total_files', 0)} unsorted file(s) ({res.get('total_size_human', '0 B')})"
    if fn_name == 'sort_unsorted_folders':
        prefix = 'Dry-run preview: ' if res.get('dry_run') else 'Sorted '
        return (
            f"{prefix}{res.get('sorted_count', 0)} file(s) into library, "
            f"{res.get('skipped_count', 0)} unspecified, {res.get('error_count', 0)} error(s)"
        )
    if fn_name == 'get_library_summary':
        return f"Library has {res.get('total_items', 0)} item(s) across {len(res.get('by_console', {}))} system(s)"
    if fn_name == 'audit_console_folder':
        return (
            f"Audited {res.get('folders_audited', 0)} folder(s): "
            f"{res.get('total_duplicates', 0)} duplicate(s), "
            f"{res.get('total_wrong_files', 0)} wrong file(s), "
            f"{res.get('total_stray_subfolders', 0)} stray subfolder(s)"
        )
    if fn_name == 'delete_unsorted_files':
        return f"Deleted {res.get('deleted_count', 0)} unsorted file(s) ({res.get('freed_human', '0 B')})"
    if fn_name == 'get_queue_status':
        c = res.get('counts') or {}
        return f"Queue ({'PAUSED' if res.get('paused') else 'ACTIVE'}): {c.get('active', 0)} active, {c.get('queued', 0)} queued, {c.get('paused', 0)} paused, {c.get('completed', 0)} done"
    if fn_name == 'cleanup_console_folder':
        prefix = 'Dry-run cleanup: ' if res.get('dry_run') else 'Cleaned '
        return (
            f"{prefix}{res.get('duplicates_removed', 0)} duplicate(s), "
            f"{res.get('wrong_removed', 0)} wrong file(s), "
            f"{res.get('relocated', 0)} relocated, "
            f"{res.get('subfolders_flattened', 0)} subfolder(s) flattened ({res.get('freed_human', '0 B')})"
        )
    return f'{fn_name}: OK'
