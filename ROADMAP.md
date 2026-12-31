English | [简体中文](ROADMAP.zh-CN.md) | [繁體中文](ROADMAP.zh-TW.md) | [日本語](ROADMAP.ja.md)

# Cubays Roadmap

What is being built and planned for Cubays core. These are plans, not promises; the order and scope may change.

For what is already shipped, see [CHANGELOG](CHANGELOG.md).

## Next

- **1.3.0: out as a pre-release**, [1.3.0-pre.11](https://github.com/Cubays/cubays/releases/tag/v1.3.0-pre.11), together with [Cunductor 0.7.0](https://github.com/Cubays/cubays-cunductor): AI clients read and change the open project through MCP (the Model Context Protocol). The stable version stays 1.2.1.
- **1.3.0, the release**: what people report about the pre-release, and what is still missing in Cunductor. Cunductor becomes 1.0.0 with it.
- **1.4.0 (exploring): Cunity, or another idea**: Cunity: work on one Cubase project together, live. Which one comes is chosen by what users ask for.
- Investigate and fix UI stalls when switching or opening projects.

## Planned

- **Managing mods on Settings > Mods**: turning off a mod that hooks into Cubase takes effect at once (only updating such a mod still needs a restart), and the notice says what happens and when.
- **Full localization**: translate Cubays core, **Settings > Mods**, and core documentation into every Cubase 16 language (English, German, French, Spanish, Italian, Portuguese, Japanese, and Simplified + Traditional Chinese), following Cubase's language setting.
- **UI polish**: keyboard navigation in Cubays popup menus, knob arc end caps, and light-mode colour fallbacks.
- **Installer in Chinese**: optional Simplified Chinese support in the Windows setup installer's wizard.
- **Check script for mod authors**: check that a mod calls Cubase internals only in `src/cubase/` and that every touchpoint table entry has an anchor and a verified build.
- **Core hooks on the chain**: every hook the core puts on a Cubase function joins the same chain as the hooks of mods, and when two hooks really conflict, the log names both sides.
- **Shared touchpoint list**: a list in the mod guide of the Cubase functions mods touch, made from the touchpoint tables of the official mods and of community mods that publish `cubase.json`, beside the functions the core hooks. When another mod already touches the same function, propose a core service instead of writing a second copy. The service proposal form takes an optional touchpoint report made on the author's own computer (nothing is sent automatically).

## Wanted services

Core services that mod authors proposed and we accepted, one line each: what it is, the target version and the issue link. None yet.

Need a Cubase function that no service offers? [CONTRIBUTING.md](CONTRIBUTING.md#when-your-mod-needs-cubase-internals) says when to post it as an idea and when to send a [Service proposal](https://github.com/Cubays/cubays/issues/new?template=service-proposal.yml); [MODS.md](docs/MODS.md#proposing-a-core-service) says how a proposal works. All proposals and their status are the issues with the label [`service-proposal`](https://github.com/Cubays/cubays/issues?q=label%3Aservice-proposal).

## Later / ideas

- **Mods tab in the Right Zone**: a Right Zone place for Cubays' own Mods tab, with a layout made for the narrow zone.
- **Core hot reload**: split the core so core updates can reload without restarting Cubase.
- **Mod tags & crash auto-disable**: add simple tags or categories to organize mods on **Settings > Mods**, and optionally auto-disable a mod after a crash.
- **Mod internals manifest**: a mod declares the Cubase internals it uses in `mod.json` (`"internals"`); the core resolves them before the mod's code runs and, on a miss, keeps the mod inactive with one notice on **Settings > Mods**.
- **Touchpoints on Settings > Mods**: list a mod's Cubase touchpoints and which of them failed on this Cubase build.
- **List of mods**: a list of Cubays mods, official and community; later **Settings > Mods** can read it.
- **Similar sounds**: for an instrument track, list presets that sound alike, and try one in the song with a click.
- **Resample to a Sampler Track**: turn the selected bars into a new Sampler Track in one step.
