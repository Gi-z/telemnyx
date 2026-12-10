import { Model, Plugin, Provider } from "@opencode/plugin"
import { THINKING_CAPABLE_MODELS, loadEnabledModels } from "./models-config"

const PROVIDER_ID = "telnyx"
const INTEGRATION_ID = "telnyx"
const PROVIDER_PACKAGE = "@opencode/ai/providers/openai-compatible"
const API_BASE = "https://api.telnyx.com/v2/ai"
const OPENAI_BASE = `${API_BASE}/openai`
const MODELS_URL = `${API_BASE}/models`
const TEXT_TASKS = new Set(["text-generation", "text generation"])

type JsonObject = Record<string, unknown>

function isObject(value: unknown): value is JsonObject {
  return typeof value === "object" && value !== null
}

function isTelnyxHostedModel(model: JsonObject): boolean {
  return typeof model.owned_by === "string" && model.owned_by.toLowerCase() === "telnyx"
}

function modelConfig(model: JsonObject): [string, JsonObject] | undefined {
  const id = typeof model.id === "string" ? model.id : undefined
  const task = typeof model.task === "string" ? model.task : undefined
  const context = typeof model.context_length === "number" ? model.context_length : undefined
  if (!id || !task || context === undefined) return undefined
  if (!TEXT_TASKS.has(task)) return undefined
  if (!isTelnyxHostedModel(model)) return undefined

  const shortId = id.includes("/") ? id.split("/").pop() ?? id : id
  const vision = model.is_vision_supported === true
  const output = typeof model.max_output_length === "number" ? model.max_output_length : 16384
  const thinking = THINKING_CAPABLE_MODELS.has(id)

  return [id, {
    name: shortId,
    limit: { context, output },
    attachment: vision,
    thinking,
  }]
}

async function fetchModels(key: string | undefined, enabledModelIDs: readonly string[]): Promise<Record<string, JsonObject>> {
  if (!key) return {}

  try {
    const response = await fetch(MODELS_URL, {
      headers: { Authorization: `Bearer ${key}` },
      signal: AbortSignal.timeout(10_000),
    })
    if (!response.ok) return {}

    const payload = (await response.json()) as unknown
    const data = isObject(payload) && Array.isArray(payload.data) ? payload.data : []
    const availableModels = new Map<string, JsonObject>()

    for (const item of data) {
      if (!isObject(item)) continue
      const parsed = modelConfig(item)
      if (!parsed) continue
      availableModels.set(parsed[0], parsed[1])
    }

    return Object.fromEntries(enabledModelIDs.flatMap((modelID) => {
      const config = availableModels.get(modelID)
      return config ? [[modelID, config] as const] : []
    }))
  } catch {
    return {}
  }
}

function modelInfo(id: string, config: JsonObject) {
  const base = Model.Info.default(Provider.ID.make(PROVIDER_ID), Model.ID.make(id))
  const limit = config.limit as { context: number; output: number }
  const vision = config.attachment === true
  const thinking = config.thinking === true

  return {
    ...base,
    name: typeof config.name === "string" ? config.name : id,
    limit,
    capabilities: {
      ...base.capabilities,
      tools: true,
      input: vision ? ["text", "image"] : ["text"],
      output: ["text"],
    },
    ...(thinking ? { body: { enable_thinking: true } } : {}),
    variants: thinking
      ? [
          { id: Model.VariantID.make("thinking"), body: { enable_thinking: true } },
          { id: Model.VariantID.make("no-thinking"), body: { enable_thinking: false } },
        ]
      : [],
  }
}

async function resolveApiKey(ctx: { integration: { connection: {
  active: (integrationID: string) => Promise<unknown>
  resolve: (connection: never) => Promise<unknown>
} } }): Promise<string | undefined> {
  const fromEnvironment = process.env.TELNYX_API_KEY?.trim()
  if (fromEnvironment) return fromEnvironment

  try {
    const connection = await ctx.integration.connection.active(INTEGRATION_ID)
    if (!connection) return undefined
    const credential = (await ctx.integration.connection.resolve(connection as never)) as
      | { type?: string; key?: unknown }
      | undefined
    if (credential?.type === "key" && typeof credential.key === "string" && credential.key.length > 0) {
      return credential.key
    }
  } catch {
    return undefined
  }
  return undefined
}

export default Plugin.define({
  id: "telnyx",
  async setup(ctx) {
    const state: { key?: string; models: ReturnType<typeof modelInfo>[] } = { models: [] }
    let ready = false

    const refresh = async () => {
      state.key = await resolveApiKey(ctx)
      const models = await fetchModels(state.key, loadEnabledModels())
      state.models = Object.entries(models).map(([id, config]) => modelInfo(id, config))
      if (!ready) return
      await Promise.all([ctx.provider.reload(), ctx.model.reload()])
    }

    await refresh()

    await ctx.integration.transform((editor) => {
      editor.update(INTEGRATION_ID, (integration) => {
        integration.name = "Telnyx"
      })
      editor.method.update({
        integrationID: INTEGRATION_ID,
        method: { type: "env", names: ["TELNYX_API_KEY"] },
      })
      editor.method.update({
        integrationID: INTEGRATION_ID,
        method: { type: "key", label: "API Key" },
      })
    })

    await ctx.provider.transform((editor) => {
      const info = {
        ...Provider.Info.empty(Provider.ID.make(PROVIDER_ID)),
        name: "Telnyx",
        activation: (state.key ? "enabled" : "auto") as "enabled" | "auto",
        integrationID: INTEGRATION_ID,
        package: PROVIDER_PACKAGE,
        // The API key comes from the integration credential at request time,
        // so it is intentionally not copied into provider settings.
        settings: { baseURL: OPENAI_BASE },
      }

      if (editor.get(PROVIDER_ID)) {
        editor.update(PROVIDER_ID, (provider) => {
          Object.assign(provider, info)
        })
        editor.models.set(PROVIDER_ID, state.models)
      } else {
        editor.add({ info, models: state.models })
      }
    })

    const tuneRequest = (event: {
      model: { variant?: string }
      options: Record<string, unknown>
    }) => {
      // Telnyx rejects an output-token cap on some models, so leave it unset.
      event.options.maxTokens = undefined
      if (event.model.variant === "no-thinking") event.options.enable_thinking = false
      else if (event.model.variant === "thinking") event.options.enable_thinking = true
    }

    await ctx.session.hook("context", tuneRequest, { providerID: PROVIDER_ID })
    await ctx.session.hook("compaction", tuneRequest, { providerID: PROVIDER_ID })
    await ctx.session.hook("generate", tuneRequest, { providerID: PROVIDER_ID })
    await ctx.session.hook("title", tuneRequest, { providerID: PROVIDER_ID })

    ready = true

    const controller = new AbortController()
    void (async () => {
      try {
        for await (const event of ctx.event.subscribe({
          types: ["credential.switched", "credential.updated", "integration.updated", "config.updated"],
          signal: controller.signal,
        })) {
          const data = (event as { data?: unknown }).data
          if (isObject(data) && "integrationID" in data && data.integrationID !== INTEGRATION_ID) continue
          await refresh()
        }
      } catch (error) {
        if (!controller.signal.aborted) console.error("telnyx plugin refresh failed", error)
      }
    })()

    return () => controller.abort()
  },
})
