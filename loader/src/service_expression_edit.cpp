// cubays.exp.expression: writing Note Expression, inside an edit of cubays.exp.arrange. Every step is one of Cubase's commands;
// after the commit it is looked whether it took effect.
#include <windows.h>
#include <unordered_set>
#include "service_expression_internal.h"

namespace cucu::service::expression {

using arrange::cubaseRefused;

namespace {

// A note of an open part, unlocked, with what an edit of it needs.
struct Target {
    PartRef   part;
    void*     note = nullptr;                                // MMidiNote*
    CuArrNote is{};
};
Verdict findTarget(const Project& project, CubaseTimeMap& map, CuArrPartId partId, CuArrNoteId id, Target& out)
{
    std::vector<void*> objects;
    if (Verdict v = arrange::findOpenPart(partId, out.part); !v.ok()) return v;
    if (Verdict v = arrange::findNotes(out.part.object, { id }, objects); !v.ok()) return v;
    const List list(project.iface, out.part.object);
    if (!list) return cubaseRefused("open the part");
    arrange::readNote(map, objects[0], list.iface(), out.is);
    out.note = arrange::eventOfObject(objects[0]);
    return {};
}

double endOf(CubaseTimeMap& map, const Target& t, const List& list)      // of the release part, from the start of the note
{
    return t.is.lengthPpq + logic::Distance(map, t.is.startPpq + t.is.lengthPpq, list.inSeconds()).ppqOf(releaseOf(t.note));
}

} // namespace

int editCurveSet(const CuHost* self, CuArrPartId partId, CuArrNoteId id, const CuExprKey* key, const CuExprPoint* points, int count)
{
    return arrange::editStep(self, [&](const Project& project) -> Verdict {
        CubaseTimeMap map(project.iface);
        Target t;
        if (Verdict v = logic::checkKey(key); !v.ok()) return v;
        if (Verdict v = findTarget(project, map, partId, id, t); !v.ok()) return v;
        const List list(project.iface, t.part.object);
        if (Verdict v = logic::checkPoints(points, count, endOf(map, t, list)); !v.ok()) return v;
        std::vector<logic::Point> curve;
        if (Verdict v = logic::curveOf(map, t.is.startPpq, points, count, curve); !v.ok()) return v;

        std::unordered_set<void*> gone;
        size_t others = 0;
        for (const PointEvent& p : readPoints(pointsOf(t.note))) {
            if (logic::sameKey(p.key, *key)) gone.insert(p.event);
            else ++others;
        }
        if (curve.empty() && gone.empty()) return {};
        if (curve.empty() && !others) {                      // nothing would be left in the note's list: it goes too
            Commands step;
            if (!step) return cubaseRefused("edit the note");
            removePoints(step, t.note, list);
            step.commit(project.iface);
            return pointsOf(t.note) ? cubaseRefused("take the curve away") : Verdict{};
        }
        if (!pointsOf(t.note)) {
            if (hasOtherData(t.note)) return refuse(CU_ARR_WRONG_KIND, -1, "the note has expression data of another kind, which would be lost");
            Commands step;
            if (!step) return cubaseRefused("edit the note");
            makePoints(step, t.note);
            step.commit(project.iface);
            if (!pointsOf(t.note)) return cubaseRefused("give the note a place for a curve");
        }

        void* node = pointsOf(t.note);
        const logic::Distance fromStart(map, t.is.startPpq, inSeconds(node));
        Commands step;
        if (!step) return cubaseRefused("edit the note");
        for (void* event : gone) step.remove(event, node);
        std::vector<void*> added;
        for (const logic::Point& p : curve) {
            void* event = newPoint(*key, fromStart.rawOf(p.ppq), p.value, t.is.channel);
            if (!event) return cubaseRefused("make a point of the curve");
            step.insert(event, node);
            added.push_back(event);
        }
        step.commit(project.iface);

        std::unordered_set<void*> there;
        for (const PointEvent& p : readPoints(node))
            if (logic::sameKey(p.key, *key)) there.insert(p.event);
        if (there != std::unordered_set<void*>(added.begin(), added.end())) return cubaseRefused("write the curve");
        return {};
    });
}

int editCurvesDelete(const CuHost* self, CuArrPartId partId, CuArrNoteId id)
{
    return arrange::editStep(self, [&](const Project& project) -> Verdict {
        CubaseTimeMap map(project.iface);
        Target t;
        if (Verdict v = findTarget(project, map, partId, id, t); !v.ok()) return v;
        if (!pointsOf(t.note)) return {};
        const List list(project.iface, t.part.object);
        Commands step;
        if (!step) return cubaseRefused("edit the note");
        removePoints(step, t.note, list);
        step.commit(project.iface);
        return pointsOf(t.note) ? cubaseRefused("take the curves away") : Verdict{};
    });
}

int editReleaseSet(const CuHost* self, CuArrPartId partId, CuArrNoteId id, double releasePpq)
{
    return arrange::editStep(self, [&](const Project& project) -> Verdict {
        CubaseTimeMap map(project.iface);
        Target t;
        if (!std::isfinite(releasePpq)) return refuse(CU_ARR_BAD_ARG, -1, "the length is no number");
        if (Verdict v = findTarget(project, map, partId, id, t); !v.ok()) return v;
        const double end = t.is.startPpq + t.is.lengthPpq;
        if (releasePpq < 0 || end + releasePpq > arrange::projectEndPpq(project.iface))
            return refuse(CU_ARR_OUT_OF_RANGE, -1, "a release part of %.3f does not fit into the project", releasePpq);
        const List list(project.iface, t.part.object);
        const double length = logic::Distance(map, end, list.inSeconds()).rawOf(releasePpq);
        Commands step;
        if (!step) return cubaseRefused("edit the note");
        setRelease(step, t.note, list, length);
        step.commit(project.iface);
        return std::fabs(releaseOf(t.note) - length) > 1e-3 ? cubaseRefused("set the release part") : Verdict{};
    });
}

} // namespace cucu::service::expression
