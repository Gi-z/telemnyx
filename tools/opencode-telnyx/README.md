# Telnyx provider for OpenCode v2 (local port)

`@telnyx/opencode` 0.1.6, published 2026-12-07, doesn't load on OpenCode v2; we use v2.5.1. Its npm README's install line is also missing `add`. See `docs/FRICTION.md`. The owner ported it to OpenCode v2 on 2026-12-09 so this project could use Telnyx-hosted models. These are the files the owner runs, copied here so the port is reviewable.

| File | What it does |
|---|---|
| `index.ts` | Registers the `telnyx` provider and integration. Fetches Telnyx-hosted text models from `https://api.telnyx.com/v2/ai/models`, adds thinking and no-thinking variants, and strips `maxTokens`, which Telnyx rejects with tools on some models. Requests go to the OpenAI-compatible endpoint `https://api.telnyx.com/v2/ai/openai`. |
| `models-config.ts` | The model allowlist logic, reused from the npm plugin. |
| `telnyx-models.json` | The owner's allowlist (`enabledModels`). |

## Install

In this repo nothing needs installing: `.opencode/plugins/telnyx` is a link to this folder. OpenCode v2 treats the project's `.opencode/` as a config directory and loads the plugin from there. Then log in once:

```sh
opencode auth login telnyx      # paste a Telnyx API key at the prompt
opencode run --model telnyx/Qwen/Qwen3.8-27B "Reply with exactly: OK"
```

Checked on 2026-12-08 (21:28 MST) with the global copy moved aside. OpenCode's log showed `loading plugin id=/Users/giz/esp/telemnyx/.opencode/plugins/telnyx entrypoint=…/tools/opencode-telnyx/index.ts`, and `Qwen/Qwen3.8-27B` answered `OK.` through the `telnyx` provider. It also works with a global copy installed alongside.

To use it outside this repo, copy it into the global config:

```sh
mkdir -p ~/.config/opencode/plugins/telnyx
cp tools/opencode-telnyx/index.ts tools/opencode-telnyx/models-config.ts ~/.config/opencode/plugins/telnyx/
```

The allowlist is read from `~/.config/opencode/telnyx-models.json`; `telnyx-models.json` here is the owner's copy. The key is resolved from the stored credential at request time. `TELNYX_API_KEY` is only used to fetch the model list, and the key isn't written into provider settings.

`opencode.json` lists no plugins (`{ "plugins": [] }`): in v2 that list is for npm packages, and local plugins are found by folder. The npm plugin must not be listed, because on v2 it fails with `failed to load plugin target=@telnyx/opencode … Plugin must export a default` (OpenCode log, 2026-12-10T02:10:40Z).

## Models used in this project

| Work | Model | Provider |
|---|---|---|
| `simulator/` (5 commits, marked "OpenCode, Qwen3.8-27B") | `Qwen/Qwen3.8-27B` | Telnyx-hosted, through this plugin |
| This port | `big-pickle` (an OpenCode free model) | OpenCode, not Telnyx |

OpenCode's session history (`~/.local/share/opencode/opencode.db`, table `session_v2`) records the same. The session "Simulator HANDOFF.md concerns" ran on model `Qwen/Qwen3.8-27B` with provider `telnyx`, using about 341k input and 45k output tokens. The port session, "@telnyx/opencode plugin export failure", ran on `big-pickle` with provider `opencode`. Three short test sessions also ran through the `telnyx` provider, on `moonshotai/Kimi-K2.6`, `zai-org/GLM-5.2` and `moonshotai/Kimi-K3`.

## Notes

- During the port, the agent printed the Telnyx API key in its tool output once. That output was sent to the model doing the port, and a copy stayed in OpenCode's local log. The key was rotated and the old one deleted on 2026-12-09.
- The npm plugin's default allowlist lists `zai-org/GLM-5.1-FP8` and `MiniMaxAI/MiniMax-M2.7`, which the API no longer offers. Newer models, such as `Qwen/Qwen3.8-27B`, `zai-org/GLM-5.3` and `moonshotai/Kimi-K3`, have to be added to `enabledModels` by hand.
