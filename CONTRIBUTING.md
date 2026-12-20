English | [简体中文](CONTRIBUTING.zh-CN.md) | [繁體中文](CONTRIBUTING.zh-TW.md) | [日本語](CONTRIBUTING.ja.md)

# Cubays Community Guide

For Cubays users and mod developers

If there is something you wish you could do in Cubase, you are welcome to build a mod for it. You can publish independently, report a problem, or propose a feature that other mods could use. You do not need to join the team or sign a confidentiality agreement to participate in public development.

## 1. Installing community mods

Native mods run inside Cubase with your account's permissions. They can access files and the network. Install mods from sources you trust. Cubays does not routinely review every community mod and cannot guarantee the safety of every release.

**Only a matching entry on the official Cubays review page establishes that Cubays has reviewed a mod.** Check the project, version, and scope of the review. A compatibility test, a source review, and an examination of a release package each cover different things. A record for one version does not cover a later version or a replacement package published under the same version number.

The review page is not yet live. Until it is available, no community mod may claim an official Cubays review. Once records are available, authors may link directly to their entries. A badge, screenshot, or author's statement alone cannot establish review status.

You may publish a mod without a review. The absence of a record does not suggest a problem with the mod. If we verify that someone claimed a Cubays review without a matching record, we treat the false claim as a serious violation of the community rules.

## 2. Publishing your own mod

**You manage your own work.** An independent mod that communicates with Cubays solely through the C interface of the Cubays mod SDK may use a licence of your choice, including a proprietary licence. The SDK exception does not extend to copying or linking core code outside its scope. See `LICENSE-EXCEPTION` and `sdk/LICENSE` in the Cubays repository.

New to mods? Start from the [mod template](https://github.com/Cubays/cubays-mod-template) and its [getting-started guide](https://github.com/Cubays/cubays-mod-template/blob/main/GETTING-STARTED.md).

Follow the technical requirements in `docs/MODS.md` for the version you target. The following rules apply to community mods.

- **Protect users.** Do not bundle malicious code, steal data, damage projects, or interfere with other mods. Explain the purpose of any collection or upload of user data and obtain consent beforehand.
- **Respect Cubase licensing.** Cubays and its mods need a genuine, licensed Cubase. Do not bypass or weaken licence checks or modify Cubase files on disk. Read icons, skin graphics, fonts, and other Cubase assets from the installed application at runtime. Do not redistribute them with a mod.
- **Check your sources.** Do not use leaked Steinberg source code or material supplied under a confidentiality agreement, even as a reference. Keep decompiled code, reverse-engineering notes, and Cubase symbol dumps out of public releases, issues, pull requests, and attachments. Code you write may refer to the internal names and offsets it needs.
- **Describe your work accurately.** Identify independent work as such. Do not impersonate Cubays or claim an endorsement you have not received. Show what you are proud of and distinguish available features from plans.

An enthusiastic description or an occasional overstatement is fine. We treat exaggerated feature claims as an ordinary violation only when they are plainly inconsistent with the facts **and** materially disrupt the community.

### Fees and paid services

Cubays encourages free sharing. We also recognise that services such as internet relays and cloud storage have ongoing costs. Charging a fee is not a violation. Make clear who operates the service, what users pay for, and how their data is handled.

If someone uses the Cubays name to mislead users into paying, or otherwise seriously harms users or undermines community trust, Cubays may explain the facts publicly, criticise the conduct, remove a listing, or decline to work with the provider.

## 3. Reporting problems and proposing features

| What you want to do | Where to start |
| --- | --- |
| Report a problem with the core | Use the **Bug report** form. Include versions, steps to reproduce, and expected behaviour. Remove personal information, credentials, and unrelated paths from logs first. |
| Report a problem with a mod | Contact the author through the mod's own repository. |
| Report a security problem | Report it privately, not in a public issue. See [SECURITY.md](SECURITY.md). |
| Propose a new or extended core service | Check existing services, functions already hooked by the core, and open proposals. Use the **Service proposal** form. |
| Suggest something Cubays could do, or say what should come next | Use the **Idea** form. Look through the open ideas first (label `idea`) and add a thumbs-up to one that matches yours. |
| Submit a pull request | The public repository is a release mirror. Maintainers review external pull requests as proposals, integrate accepted changes themselves, and link to the release when it ships. |

### When your mod needs Cubase internals

Use an existing service first. If your mod needs its own touchpoints, follow [Internals (layer 3)](docs/MODS.md#internals-layer-3) and [Rules for a mod's own internals](docs/MODS.md#rules-for-a-mods-own-internals) in `docs/MODS.md`. Propose a category when a second mod needs it **or** when it has held across two Cubase builds.

### What to include in a service proposal

The **Service proposal** form asks for what a proposal needs; the rules it refers to are written once, in the `docs/MODS.md` sections above.

Before proposing, check for overlap in `docs/MOD-TOUCHPOINTS.md`, the generated public list of the Cubase functions the official mods touch (beside "Cubase functions the core hooks" in `docs/MODS.md`). You can also run `scripts/reuse_scan.py` from the Cubays repository locally; it does not upload the report. Pasting the output into the form is optional.

### Licence statement for service proposals and pull requests

> I may submit this, and I license what I post here under the licences this repository uses: GNU GPL version 3 with the additional permissions in LICENSE-EXCEPTION for the core, MIT for the SDK (sdk/, so the adapter header).

This statement covers your submission. You do not have to license your entire independent mod to Cubays or sign a separate agreement for an ordinary proposal.

Follow the original issue for the decision and status. The maintainers set one status label per proposal, as listed in [Proposing a core service](docs/MODS.md#proposing-a-core-service) in `docs/MODS.md`; an accepted proposal is listed in the ROADMAP with its target version. Proposals from the form carry `service-proposal`. Once the service ships, switch to it, check that the functions you call are available, update `minCubays`, and remove the duplicate touchpoints.

## 4. When Cubays adopts a contribution

Official Cubays releases are free of charge and open source. We respect contributors' credit preferences and retain required notices. Within the rights granted to us, Cubays decides how to integrate, change, release, replace, or discontinue official features.

| Contribution | Who maintains it |
| --- | --- |
| An independent mod listed or recommended by Cubays | Its author continues to manage and maintain it. |
| An idea that Cubays implements | Cubays arranges implementation and maintenance. A suggestion, bug report, or one-time fix carries no ongoing maintenance duty. |
| A feature requiring ongoing work, or a complete mod adopted by Cubays | Before adoption, we agree with you on the parts you will look after. We ask the original contributor to maintain those parts first. Cubays handles integration and releases and may assist or take over as capacity permits. |

If you can no longer maintain a contribution, let us know when you can and leave the known issues and verification steps with us. We may look for another maintainer. If no one can continue, Cubays may suspend or end support and inform affected users. Stepping away is not a violation.

## 5. Resolving concerns

We normally raise minor issues privately and close them once corrected. For repeated violations, false claims of official review, or other serious misconduct, Cubays may publish findings, remove links, or place affected versions on a public blocklist. If there is credible evidence of imminent serious harm, we may warn users while we investigate.

A notice will identify the affected versions, explain the concern, describe what users can do, and give a way to request a review. Authors and users may submit fixes or evidence that a decision was mistaken. We will correct mistakes through the original channel. Please do not repost private information or leaked files in public discussions.
