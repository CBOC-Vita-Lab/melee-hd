#include "gobjproc.h"

#include "debug.h"
#include "gobj.h"
#include "objalloc.h"

static u64 s_activePLinkMask[8];

/**
 * Inserts a new GObjProc
 */
void HSD_GObjProc_QueueProc(HSD_GObjProc* gproc)
{
    HSD_GObj* proc_gobj;
    HSD_GObjProc* dst_proc;
    HSD_GObjProc** tail_slot;
    HSD_GObjProc* tail;
    u8 s_link;
    int p_link;
    int stride;

    proc_gobj = gproc->gobj;
    s_link = gproc->s_link;
    p_link = proc_gobj->p_link;
    stride = HSD_GObjLibInitData.p_link_max + 1;
    tail_slot = &HSD_GObj_ProcList[p_link + s_link * stride];
    tail = *tail_slot;

    // Scan through this GObjProc until we find a destination GObjProc
    // with the same s_link where we can insert it.
    //
    // Start at the current proc's GObj, and scan backwards through
    // all previous GObjs' procs.
    if (tail != NULL) {
        if (tail->gobj == proc_gobj || proc_gobj->next == NULL) {
            *tail_slot = gproc;
            dst_proc = tail;
            goto insert_at_dst;
        }
        for (dst_proc = proc_gobj->proc; dst_proc != NULL;
             dst_proc = dst_proc->child)
        {
            if (dst_proc->s_link == s_link) {
                if (tail == dst_proc) {
                    *tail_slot = gproc;
                }
                goto insert_at_dst;
            }
        }
        if (tail->gobj == proc_gobj->prev) {
            *tail_slot = gproc;
            dst_proc = tail;
            goto insert_at_dst;
        }
        {
            HSD_GObj* cur_gobj = proc_gobj->prev;
            while (cur_gobj != NULL) {
                dst_proc = cur_gobj->proc;
                while (dst_proc != NULL) {
                    if (dst_proc->s_link == s_link) {
                        if (tail == dst_proc) {
                            *tail_slot = gproc;
                        }
                        goto insert_at_dst;
                    }
                    dst_proc = dst_proc->child;
                }
                cur_gobj = cur_gobj->prev;
            }
        }
    } else {
        *tail_slot = gproc;
        if (s_link < 8 && (unsigned) p_link < 64) {
            s_activePLinkMask[s_link] |= (1ULL << p_link);
        }
    }

    // If we got here, we still don't have a destination,
    // so scan through the global GObjProcs instead.
    if (s_link < 8 && (unsigned) p_link < 64) {
        u64 below = (p_link > 0)
                        ? (s_activePLinkMask[s_link] & ((1ULL << p_link) - 1ULL))
                        : 0ULL;
        while (below != 0ULL) {
            int q = 63 - __builtin_clzll(below);
            dst_proc = HSD_GObj_ProcList[q + s_link * stride];
            if (dst_proc != NULL) {
                goto insert_at_dst;
            }
            s_activePLinkMask[s_link] &= ~(1ULL << q);
            below &= ~(1ULL << q);
        }
    } else {
        while (p_link-- != 0) {
            dst_proc = HSD_GObj_ProcList[p_link + s_link * stride];
            if (dst_proc != NULL) {
                goto insert_at_dst;
            }
        }
    }

    // If we're still continuing, we haven't found a valid
    // destination, so just put it at the front of the global list.
    if (true) {
        gproc->next = HSD_GObj_GObjProcHead[s_link];
        HSD_GObj_GObjProcHead[s_link] = gproc;
        gproc->prev = NULL;
    } else {
        // Alternatively, we jump here if we have a valid destination,
        // so we insert it in the linked list.
    insert_at_dst:
        gproc->next = dst_proc->next;
        dst_proc->next = gproc;
        gproc->prev = dst_proc;
    }

    // We've now inserted the GObjProc properly, so regardless of insertion
    // method, update any other struct fields / globals we need to.
    if (gproc->next != NULL) {
        gproc->next->prev = gproc;
    }
    gproc->child = proc_gobj->proc;
    proc_gobj->proc = gproc;
    if (HSD_GObj_DelayedProcInfo.x0.x0.in_delayed_proc &&
        gproc->prev == HSD_GObj_CurrentInvokedProc &&
        gproc->next == HSD_GObj_NextInvokedProc &&
        s_link == HSD_GObj_CurrentInvokedSLink)
    {
        HSD_GObj_NextInvokedProc = gproc;
    }
}

void HSD_GObjProc_UnqueueProc(HSD_GObjProc* gproc)
{
    int p_link = gproc->gobj->p_link;
    int s_link = gproc->s_link;
    if (HSD_GObj_DelayedProcInfo.x0.x0.in_delayed_proc &&
        gproc == HSD_GObj_NextInvokedProc)
    {
        HSD_GObj_NextInvokedProc = gproc->next;
    }
    if (gproc ==
        HSD_GObj_ProcList[p_link +
                          s_link * (HSD_GObjLibInitData.p_link_max + 1)])
    {
        if (gproc->prev != NULL && gproc->prev->gobj->p_link == p_link) {
            HSD_GObj_ProcList[p_link +
                              s_link * (HSD_GObjLibInitData.p_link_max + 1)] =
                gproc->prev;
        } else {
            HSD_GObj_ProcList[p_link +
                              s_link * (HSD_GObjLibInitData.p_link_max + 1)] =
                NULL;
            if (s_link < 8 && (unsigned) p_link < 64) {
                s_activePLinkMask[s_link] &= ~(1ULL << p_link);
            }
        }
    }
    if (gproc->prev != NULL) {
        gproc->prev->next = gproc->next;
    } else {
        HSD_GObj_GObjProcHead[s_link] = gproc->next;
    }
    if (gproc->next != NULL) {
        gproc->next->prev = gproc->prev;
    }
}

void HSD_GObjProc_UnlinkProcFromGObj(HSD_GObjProc* gproc)
{
    HSD_GObj* gobj = gproc->gobj;
    HSD_GObjProc_UnqueueProc(gproc);
    if (gobj->proc == gproc) {
        gobj->proc = gproc->child;
    } else {
        HSD_GObjProc* cur = gobj->proc;
        while (cur->child != gproc) {
            cur = cur->child;
        }
        cur->child = gproc->child;
    }
}

static inline void assertProc(HSD_GObjProc* gproc)
{
    HSD_ASSERT(31, gproc);
}

HSD_GObjProc* HSD_GObj_SetupProc(HSD_GObj* gobj, HSD_GObjEvent func, u8 pri)
{
    HSD_GObjProc* gproc;

    u8 _[8];

    gproc = HSD_ObjAlloc(&gobjproc_alloc_data);
    assertProc(gproc);
    HSD_ASSERT(216, pri <= HSD_GObjLibInitData.gproc_pri_max);
    /// @todo: should the priorities be an enum that illustrates what they are?
    gproc->s_link = pri;
    gproc->flags_1 = gproc->flags_2 = 0;
    gproc->flags_3 = 3;
    gproc->gobj = gobj;
    gproc->on_invoke = func;
    HSD_GObjProc_QueueProc(gproc);
    return gproc;
}

void HSD_GObjProc_RemoveProc(HSD_GObjProc* gproc)
{
    if (!HSD_GObj_DelayedProcInfo.x0.x0.in_delayed_proc &&
        gproc == HSD_GObj_CurrentInvokedProc)
    {
        HSD_GObj_DelayedProcInfo.x0.x0.delay_remove_proc = true;
    } else {
        HSD_GObjProc_UnlinkProcFromGObj(gproc);
        HSD_ObjFree(&gobjproc_alloc_data, gproc);
    }
}

void HSD_GObjProc_RemoveAllProcs(HSD_GObj* gobj)
{
    HSD_GObjProc* cur = gobj->proc;
    while (cur != NULL) {
        HSD_GObjProc* next = cur->child;
        HSD_GObjProc_RemoveProc(cur);
        cur = next;
    }
}
