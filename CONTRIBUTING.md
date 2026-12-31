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
| Report a bug in the core | An issue with the **Bug report** form. Include versions, steps to reproduce, and expected behaviour. Remove personal information, credentials, and unrelated paths from logs first. |
| Report a problem with a mod | Contact the author through the mod's own repository. |
| Fix something in one of our mods | A [pull request](#pull-requests) in the mod's own repository, taken in by the same rules as for the core. |
| Report a security problem | Report it privately, not in a public issue. See [SECURITY.md](SECURITY.md). |
| Propose a new or extended core service that [meets the bar](#when-your-mod-needs-cubase-internals) | An issue with the **Service proposal** form, and only there. Check existing services, functions already hooked by the core, and open proposals first. |
| Suggest something Cubays could do, or say what should come next | [Discussions > Ideas](https://github.com/Cubays/cubays/discussions/categories/ideas). Look first, and upvote an idea that matches yours. |
| Ask a question, or ask before you start something big | [Discussions > Q&A](https://github.com/Cubays/cubays/discussions/categories/q-a) |
| Show your mod | [Discussions > Show and tell](https://github.com/Cubays/cubays/discussions/categories/show-and-tell) |
| Send a real change: a core change or an SDK example | A [pull request](#pull-requests). |

Discussions about Cubays and all its mods are in the [main repository](https://github.com/Cubays/cubays/discussions). A mod's bugs stay in the mod's own repository.

Keep to one topic per proposal or pull request. Before you write something big, ask in Q&A. We give a first answer to a proposal, a pull request, or such a question within 7 days: a decision or questions. It does not mean the work will be finished by then.

### Pull requests

A pull request is for a real change: a fix to one of our mods, sent to that mod's own repository, or, in this repository, one of two kinds:

- a **core change**: a fix or an improvement, or the code of a proposal we have already accepted;
- an **SDK example**: code that shows how to use the SDK. Put it in a folder of its own with a short README; we choose its final place when we take it in.

A new service needs an accepted proposal first. An interface draft without a working implementation is not a pull request. The [pull request template](.github/pull_request_template.md) asks for what we need to review it.

Show that the version you send works in a real Cubase: what you did, what you expected and what came back, on which exact build, with proof (log lines, screenshots or a recording). If its effect can be seen, add something that shows it, such as a recording or an HTML page, and say which parts show the real Cubase. Say what still fails or is not tested. If this is missing, we ask for it before we review.

Each release is generated from our own repository, so a change that is only merged on GitHub would be lost. We review your pull request, and an accepted one goes one of two ways:

- **Usable as it is** (tested, no changes needed): we take it into our repository first, then merge it on GitHub when the version that carries it is released, so the public repository holds no unreleased code. Until then it stays open, and we say in it that it is accepted. It stays your own commit and shows as Merged.
- **Needs small changes** (tidying, optimising, fitting our conventions; about an hour of our work at most): we make them while taking it into our repository, ship it with a version, then close the pull request with a link to that release. **Closed this way means adopted**, and we say so in the pull request.

Both ways count as adopted. For credit, see [section 4](#4-when-cubays-adopts-a-contribution).

If it needs more than that, such as another interface or large parts rewritten, it is not accepted yet: we list what has to change, and you change it. The pull request stays open, and we review it again.

### When your mod needs Cubase internals

Use an existing service first. If your mod needs its own touchpoints, follow [Internals (layer 3)](docs/MODS.md#internals-layer-3) and [Rules for a mod's own internals](docs/MODS.md#rules-for-a-mods-own-internals) in `docs/MODS.md`. Propose a category when a second mod needs it **or** when it has held across two Cubase builds. If neither is true yet, do not write an interface draft: open a post in [Discussions > Ideas](https://github.com/Cubays/cubays/discussions/categories/ideas).

### What to include in a service proposal

The **Service proposal** form asks for what a proposal needs; the rules it refers to are written once, in the `docs/MODS.md` sections above. Bring the proposal [merge-ready](docs/MODS.md#merge-ready-internals), with a working implementation in your own mod.

Proposing and building are two steps, so that nobody builds for nothing:

1. **Propose.** The category is split out and works in your own mod, with proof from a real Cubase. You do not need a version for the core yet. We decide, and agree the interface with you in the issue: its name, functions and results.
2. **Build, once it is accepted.** Make the agreed service in your fork of Cubays, run it there with your mod, and send it as a [pull request](#pull-requests). We review it and ship it with a version. If we need the service ourselves, we may build it; we then say so in the issue.

If we decline, your mod keeps its own implementation.

Before proposing, check for overlap in `docs/MOD-TOUCHPOINTS.md`, the generated public list of the Cubase functions the official mods touch (beside "Cubase functions the core hooks" in `docs/MODS.md`). You can also run `scripts/reuse_scan.py` from the Cubays repository locally; it does not upload the report. Pasting the output into the form is optional.

### Licence statement for service proposals and pull requests

> I may submit this, and I license what I post here under the licences this repository uses: GNU GPL version 3 with the additional permissions in LICENSE-EXCEPTION for the core, MIT for the SDK (sdk/, so the adapter header).

This statement covers your submission. You do not have to license your entire independent mod to Cubays or sign a separate agreement for an ordinary proposal.

Follow the original issue for the decision and status. The maintainers set one status label per proposal, as listed in [Proposing a core service](docs/MODS.md#proposing-a-core-service) in `docs/MODS.md`; an accepted proposal is listed in the ROADMAP with its target version. Proposals from the form carry `service-proposal`. Once the service ships, switch to it, check that the functions you call are available, update `minCubays`, and remove the duplicate touchpoints.

## 4. When Cubays adopts a contribution

Official Cubays releases are free of charge and open source. We retain required notices. Within the rights granted to us, Cubays decides how to integrate, change, release, replace, or discontinue official features.

**Credit.** When we adopt your work, the CHANGELOG thanks you, and if we had to rework it, the release commit names you as co-author, unless you would rather not be named. A pull request merged as it is stays your own commit. Tell us in your proposal or pull request which name or GitHub account to use.

| Contribution | Who maintains it |
| --- | --- |
| An independent mod listed or recommended by Cubays | Its author continues to manage and maintain it. |
| An idea that Cubays implements | Cubays arranges implementation and maintenance. A suggestion, bug report, or one-time fix carries no ongoing maintenance duty. |
| A feature requiring ongoing work, or a complete mod adopted by Cubays | Before adoption, we agree with you on the parts you will look after. We ask the original contributor to maintain those parts first. Cubays handles integration and releases and may assist or take over as capacity permits. |

If you can no longer maintain a contribution, let us know when you can and leave the known issues and verification steps with us. We may look for another maintainer. If no one can continue, Cubays may suspend or end support and inform affected users. Stepping away is not a violation.

## 5. Resolving concerns

We normally raise minor issues privately and close them once corrected. For repeated violations, false claims of official review, or other serious misconduct, Cubays may publish findings, remove links, or place affected versions on a public blocklist. If there is credible evidence of imminent serious harm, we may warn users while we investigate.

A notice will identify the affected versions, explain the concern, describe what users can do, and give a way to request a review. Authors and users may submit fixes or evidence that a decision was mistaken. We will correct mistakes through the original channel. Please do not repost private information or leaked files in public discussions.
