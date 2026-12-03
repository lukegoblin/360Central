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
    resp = requests.get(f'{norm_url}/models', headers=_build_headers(api_key), timeout=timeout)
    if not resp.ok:
        raise RuntimeError(_extract_http_error(resp))
    payload = resp.json()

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
    return cleaned.strip()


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
                    'search_type': {'type': 'string', 'enum': ['all', 'games', 'packs'], 'description': 'Filter by games, packs, or all.'},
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
                'Returns the pack title, description, and individual file titles so you can judge relevance and filter by keywords.'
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
                        'description': 'Optional list of keywords (match files containing any of these words in their title/filename).',
                    },
                    'exclude_keywords': {
                        'type': 'array',
                        'items': {'type': 'string'},
                        'description': 'Optional list of words to skip in filenames (e.g. ["beta", "proto", "demo", "japan"]).',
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
            'name': 'collect_games_by_budget',
            'description': (
                'High-level smart collector: searches popular Internet Archive items & ROM packs for a console using optional '
                'keywords/exclusions, skips non-game items (manuals/OSTs/magazines), already-installed titles, and duplicate/beta dumps, '
                'and selects playable game files up to `max_total_gb`. Stores the exact file list under a `plan_id` (returning pack '
                'titles and selected file titles) and can immediately queue downloads if `auto_queue` is true.'
            ),
            'parameters': {
                'type': 'object',
                'properties': {
                    'console': {'type': 'string', 'description': 'Target console key (e.g. "n64", "ps1", "gba", "snes", "xbox360", "xbox_og").'},
                    'max_total_gb': {'type': 'number', 'description': 'Target size budget in gigabytes (e.g. 10, 50, 100).'},
                    'query': {'type': 'string', 'description': 'Optional primary topic/genre/title query (e.g. "rpg", "mario", "usa").'},
                    'keywords': {
                        'type': 'array',
                        'items': {'type': 'string'},
                        'description': 'Optional alternative keywords/franchises/tags to search across (e.g. ["zelda", "mario", "banjo", "goldeneye"]).',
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
                                'filename': {'type': 'string'},
                                'item_title': {'type': 'string'},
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

OTHER GUIDELINES:
- Always call tools rather than guessing file names, pack contents, sizes, or library contents.
- Search with different keywords when helpful: use `search_archive`'s `keywords`, `keyword_mode` ("any"/"all"), `exclude_keywords`, and `sort_by` ("downloads"/"relevance"/"date"), or run follow-up searches with alternative terms ("No-Intro", "Redump", "USA", "1G1R", franchise names).
- Folder layout rule: Salvia emulator folders (`psx/`, `n64/`, `gba/`, `snes/`, etc.) store game files FLAT directly inside the console folder (no extra game subfolders).
- Bulk budget requests (e.g. "find 100GB of popular N64 games and add them to my library"): prefer `collect_games_by_budget` (`auto_queue=true` when asked to add/download; `auto_queue=false` if only asked to list). Report exact counts and GB honestly if the available library is smaller than requested.
- Sorting unsorted folders (`Downloads` / `LargeFiles`): call `sort_unsorted_folders` (defaulting to `folders=["downloads", "large_files"]`).
- Auditing/cleaning folders for duplicates, wrong files, or stray subfolders: call `audit_console_folder` or `cleanup_console_folder`.
- Keep final answers concise, concrete, and accurate."""


def run_ai_agent(
    user_prompt,
    ai_settings,
    tool_handlers,
    history_messages=None,
    shared_plans=None,
    on_event=None,
    cancel_event=None,
):
    """Run a bounded OpenAI-compatible tool-calling loop for 360Central.

    `tool_handlers` maps each tool name in `AGENT_TOOLS` to a callable accepting `(args_dict, run_ctx)`.
    Returns a dict with `reply`, `steps`, `download_task_ids`, `sorted_count`, and `library_changed`.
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
    max_steps = cfg['max_steps']
    chat_url = f"{cfg['base_url']}/chat/completions"
    headers = _build_headers(cfg['api_key'])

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

        resp = requests.post(chat_url, headers=headers, json=payload, timeout=cfg['timeout'])
        if resp.status_code in (400, 422) and step_idx == 0:
            # Retry without tool_choice in case a local OpenAI-compat server rejects tool_choice='auto'
            payload.pop('tool_choice', None)
            resp = requests.post(chat_url, headers=headers, json=payload, timeout=cfg['timeout'])
        if not resp.ok:
            raise RuntimeError(_extract_http_error(resp))

        data = resp.json()
        choices = data.get('choices') or []
        if not choices:
            raise RuntimeError('AI server returned no response choices.')

        assistant_msg = choices[0].get('message') or {}
        raw_content = assistant_msg.get('content') or ''
        tool_calls = assistant_msg.get('tool_calls') or []

        if not tool_calls and raw_content:
            tool_calls = _parse_fallback_tool_calls(raw_content)

        if not tool_calls:
            final_reply = strip_thinking_tags(raw_content) or 'Done.'
            break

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
            if isinstance(raw_args, str):
                try:
                    parsed_args = json.loads(raw_args) if raw_args.strip() else {}
                    if isinstance(parsed_args, str):
                        parsed_args = json.loads(parsed_args)
                    if not isinstance(parsed_args, dict):
                        parsed_args = {}
                except json.JSONDecodeError:
                    parsed_args = {}
            elif isinstance(raw_args, dict):
                parsed_args = raw_args
            else:
                parsed_args = {}

            _emit('tool', f'Running {fn_name}...', {'tool': fn_name, 'args': parsed_args})
            t0 = time.monotonic()

            handler = tool_handlers.get(fn_name)
            if not handler:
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
            resp = requests.post(
                chat_url,
                headers=headers,
                json={'model': cfg['model'], 'messages': messages, 'temperature': cfg['temperature']},
                timeout=cfg['timeout'],
            )
            if resp.ok:
                final_reply = strip_thinking_tags(resp.json()['choices'][0]['message'].get('content', ''))
        except Exception:
            pass
        if not final_reply:
            final_reply = 'Completed tool steps: ' + '; '.join(s['summary'] for s in steps_log)

    return {
        'reply': final_reply,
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
        return f"Found {res.get('total', 0):,} IA results (showing {len(res.get('items', []))})"
    if fn_name == 'inspect_archive_files':
        return f"Inspected {res.get('identifier', '')}: {res.get('matched_count', 0)} playable files"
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
