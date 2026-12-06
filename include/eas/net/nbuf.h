/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Network buffer (nbuf) - reference-counted packet buffer chain
 *
 * One allocation per NODE with pre-reserved headroom for pushing
 * protocol headers (Ethernet -> IP -> TCP/UDP) on the TX path, and
 * for stripping them on the RX path -- the Linux sk_buff
 * "reserve / push / pull" philosophy.  Nodes chain into a packet via
 * @c next (lwip pbuf / mynewt mbuf style); a packet is the chain
 * hanging off its head nbuf.
 *
 * Node layout in memory:
 *
 *   +--------------------------------------+
 *   | struct nbuf | <headroom> | <payload> |
 *   +--------------------------------------+
 *   ^             ^           ^
 *   head          payload     payload + len
 *
 *   head     points to the start of the node's backing store (fixed)
 *   payload  points to the first valid data byte (moves with push/pull)
 *   len      number of valid bytes starting at payload (this node only)
 *   size     total backing-store capacity (excluding the struct)
 *
 * Chain invariants (lwip pbuf semantics, kept for every node):
 *
 *   tot_len == len + (next ? next->tot_len : 0)
 *
 * A standalone single-node packet simply has next == NULL and
 * tot_len == len, which is how every pre-chaining caller behaves --
 * all flat-buffer code paths keep working unchanged.  A chain is
 * always ONE packet, never a queue of packets: queues in this stack
 * wrap nbuf pointers in container structs (tcp_seg, arp_pend,
 * sock_rx_ent).
 *
 * Header operations operate on the head node's headroom:
 *   nbuf_push(nbuf, n)      move payload backward by n, len += n (prepend header)
 *   nbuf_pull(nbuf, n)      move payload forward by n, len -= n (strip header)
 * Both adjust @c tot_len with @c len, preserving the invariant.  For
 * header access via nbuf_data() on a chain, linearize the prefix
 * first with nbuf_pullup().
 *
 * Each node is reference-counted.  The head handle owns one
 * reference; chain links do not add any (nbuf_cat() absorbs the
 * caller's tail reference into the link, nbuf_chain() keeps it by
 * taking one extra).  nbuf_free() walks the chain: it decrements
 * each node's count, releases the zero-count ones and stops at the
 * first survivor -- so nbuf_ref(head) pins the whole chain, and a
 * tail shared via nbuf_chain() survives its head.
 */

#ifndef NET_NBUF_H
#define NET_NBUF_H

#include <stddef.h>
#include <stdint.h>

#include <eas/slist.h>
#include <eas/net/err.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Ethernet + IP + TCP header sizes for headroom calculation. */
#define NET_NBUF_ETH_HLEN  14u
#define NET_NBUF_IPv4_HLEN 20u
/* TCP header plus room for a 4-byte MSS option. */
#define NET_NBUF_TCP_HLEN 24u
#define NET_NBUF_UDP_HLEN 8u

/**
 * Default total headroom reserved on allocation, enough to push
 * Ethernet + IP + TCP headers (14 + 20 + 20 = 54).
 */
#define NET_NBUF_HEADROOM (NET_NBUF_ETH_HLEN + NET_NBUF_IPv4_HLEN + NET_NBUF_TCP_HLEN)

/**
 * Default payload capacity per nbuf.  Sized to hold a full TCP segment
 * (MSS + headers) so the vast majority of packets need exactly one
 * nbuf.  Oversized frames can use a larger allocation via
 * nbuf_alloc().
 */
#define NET_NBUF_PAYLOAD_SIZE 1600u

struct nbuf {
	/** Next node of the same packet's chain, NULL at the tail. */
	struct nbuf *next;
	uint8_t *head;
	uint8_t *payload;
	uint16_t len;
	/** This node plus every successor: len + (next ? next->tot_len : 0). */
	uint16_t tot_len;
	uint16_t size;
	uint8_t ref;
	uint8_t flags;
};

/** This nbuf carries a broadcast Ethernet frame (RX). */
#define NBUF_FLAG_BROADCAST 0x01u
/** This nbuf carries a multicast Ethernet frame (RX). */
#define NBUF_FLAG_MULTICAST 0x02u
/** An Ethernet header has been pushed (TX): the frame is
 * wire-complete.  Set by net_ethernet_out(); the TCP retransmit
 * path uses it to skip segments still parked in an ARP pending
 * queue (no Ethernet header yet). */
#define NBUF_FLAG_ETH_HDR 0x04u

/**
 * @brief Allocate an nbuf with custom headroom and payload size.
 *
 * Served from the devicetree-described static pool set
 * (eas,nbuf-pools) when a pool's block budget fits -- the smallest
 * fitting class wins, a full class falls through to the next larger
 * one.  Boards without an nbuf-pools node, and requests beyond every
 * class's budget or with every pool exhausted, go to the heap.
 *
 * @param headroom  Bytes to reserve before the data area.
 * @param size   Maximum payload capacity needed.
 * @return Pointer on success, NULL on out-of-memory.
 */
struct nbuf *nbuf_alloc(uint16_t headroom, uint16_t size);

/**
 * @brief Build every DT-described pool's free list.
 *
 * Called once from net_init(); without it the pool free lists start
 * empty and every allocation runs on the heap.
 */
void nbuf_init(void);

/**
 * @brief Decrement the reference count and free if it reaches zero.
 *
 * Chain-aware: walks the chain from @p nb, decrementing each node's
 * reference count and releasing the zero-count ones, stopping at the
 * first node that survives (a tail shared via nbuf_chain() keeps the
 * rest alive).  A standalone nbuf behaves exactly as before.  May be
 * called from any context that owns a reference.
 *
 * @param nb  Head of the buffer chain to free (may be NULL, no-op).
 */
void nbuf_free(struct nbuf *nb);

/**
 * @brief Prepend @p size bytes to the front of the buffer.
 *
 * Moves @c payload backward and increases @c len.  Returns a pointer to
 * the newly exposed region so the caller can fill in a header.
 *
 * @param nb    Buffer.
 * @param size  Bytes to prepend.
 * @return Pointer to the new payload, or NULL if insufficient headroom.
 */
void *nbuf_push(struct nbuf *nb, uint16_t size);

/**
 * @brief Strip @p size bytes from the front of the buffer.
 *
 * Moves @c payload forward and decreases @c len.
 *
 * @param nb    Buffer.
 * @param size  Bytes to strip.
 * @return Pointer to the old payload (the stripped data), or NULL if
 *         @p size exceeds @c len.
 */
void *nbuf_pull(struct nbuf *nb, uint16_t size);

/**
 * @brief Total length of the packet carried by @p nb's chain.
 *
 * @param nb  Head of a chain (any node works, summing from there).
 * @return tot_len: the node's data plus all its successors'.
 */
static inline uint16_t nbuf_pktlen(const struct nbuf *nb)
{
	return nb->tot_len;
}

/**
 * @brief Concatenate two chains, absorbing the caller's tail reference.
 *
 * Appends @p t at the end of @p h's chain and fixes every head node's
 * @c tot_len.  The @c next link takes over the caller's reference on
 * @p t: the caller must NOT free or otherwise use @p t afterwards.
 *
 * @param h  Head of the chain to extend (must not be NULL).
 * @param t  Head of the chain to append (must not be NULL or @p h).
 */
void nbuf_cat(struct nbuf *h, struct nbuf *t);

/**
 * @brief Concatenate two chains, keeping the caller's tail reference.
 *
 * Like nbuf_cat(), but @p t's reference count is incremented first:
 * the caller keeps ownership and must still nbuf_free() it once.
 * Use this to share one tail between several packets.
 *
 * @param h  Head of the chain to extend (must not be NULL).
 * @param t  Head of the chain to append (must not be NULL or @p h).
 */
void nbuf_chain(struct nbuf *h, struct nbuf *t);

/**
 * @brief Get a pointer to data at @p offset from payload.
 *
 * Contiguous view into the HEAD node only: @p offset must land
 * within nb->len.  For chains, linearize the prefix first
 * (nbuf_pullup()) or copy out (nbuf_copyout()).
 *
 * @param nb     Buffer.
 * @param offset Byte offset from payload.
 * @return Pointer into the buffer, or NULL if offset exceeds len.
 */
void *nbuf_data(const struct nbuf *nb, uint16_t offset);

/**
 * @brief Append @p size bytes to the tail of the buffer (RX drivers).
 *
 * After DMA wrote @p size bytes into the data area, the driver calls
 * this to publish them: moves @c tail semantics into @c len, mirroring
 * Linux @c skb_put().  The space must fit in the remaining capacity.
 * Only valid on a standalone or head node: it advances @c tot_len
 * with @c len.
 *
 * @param nb   Buffer.
 * @param size Bytes received (to append).
 * @return Pointer to the appended region, or NULL if it exceeds the
 *         backing-store capacity.
 */
void *nbuf_put(struct nbuf *nb, uint16_t size);

/**
 * @brief Copy bytes out of a chain into a flat buffer.
 *
 * Walks the chain from @p nb, gathering @p len bytes starting at
 * @p offset (both relative to the chain head's payload).  Stops at
 * the end of the chain; reports how much it actually found.
 *
 * @param nb      Head of the chain to read.
 * @param offset  Byte offset into the chain's data.
 * @param dst     Destination buffer (at least @p len bytes).
 * @param len     Bytes to copy.
 * @return Number of bytes copied (0 or short if the chain ends first).
 */
size_t nbuf_copyout(const struct nbuf *nb, uint16_t offset, void *dst, size_t len);

/**
 * @brief Write flat bytes into a chain at @p offset.
 *
 * The region [offset, offset + len) must lie within the chain's
 * existing data (offset + len <= tot_len); to grow past the end use
 * nbuf_append() instead.
 *
 * @param nb      Head of the chain to write into.
 * @param offset  Byte offset into the chain's data.
 * @param src     Source buffer.
 * @param len     Bytes to write.
 * @return NET_ERR_OK, or NET_ERR_ARG if the region does not fit.
 */
net_err_t nbuf_copyin(struct nbuf *nb, uint16_t offset, const void *src, size_t len);

/**
 * @brief Append flat data at the tail of a chain, growing it.
 *
 * Fills the last node's free tail room first; whatever does not fit
 * goes into one newly allocated node that is catted onto the chain.
 * On allocation failure a prefix of the data may already have been
 * appended and NULL is returned (os_mbuf_append semantics).
 *
 * @param nb    Head of the chain to extend.
 * @param data  Bytes to append (may be NULL iff @p len is 0).
 * @param len   Number of bytes; must fit a uint16_t.
 * @return @p nb on success, NULL on failure.
 */
struct nbuf *nbuf_append(struct nbuf *nb, const void *data, size_t len);

/**
 * @brief Make the first @p size bytes of a chain contiguous in the head.
 *
 * If the head node already carries @p size bytes this is the identity.
 * Otherwise a new head node (with the old head's headroom, so header
 * pushes still work) is allocated, the prefix is copied into it, the
 * fully consumed nodes are released and the remainder is re-chained
 * behind the new head.  The whole chain must be caller-private (its
 * head must not be shared: ref == 1).
 *
 * @param nb    Head of the chain.
 * @param size  Bytes the head must carry contiguously.
 * @return New chain head (cast headers via nbuf_data(nb, 0) now), or
 *         NULL if @p size exceeds the chain or allocation fails
 *         (the original chain is then untouched).
 */
struct nbuf *nbuf_pullup(struct nbuf *nb, uint16_t size);

/**
 * @brief Strip @p size bytes from the front of a chain, dropping
 *        emptied nodes.
 *
 * Unlike nbuf_pull() (which only moves the head node's payload),
 * this walks on: nodes fully consumed by @p size are severed and
 * freed, and the first surviving node becomes the new head.
 *
 * @param nb    Head of the chain.
 * @param size  Bytes to strip.
 * @return New chain head (NULL if the whole chain was consumed).
 */
struct nbuf *nbuf_pull_free(struct nbuf *nb, uint16_t size);

/**
 * @brief Deep-copy a chain into one flat node.
 *
 * Preserves the head's headroom and flags; the copy carries the same
 * tot_len of data.  The original chain is untouched (the caller keeps
 * its reference -- this is the transient-linearization primitive for
 * flat-memory consumers such as the driver TX handoff).
 *
 * @param nb  Head of the chain to copy.
 * @return New single-node nbuf, or NULL on allocation failure.
 */
struct nbuf *nbuf_clone(const struct nbuf *nb);

/**
 * @brief Collapse a whole chain into a single node, replacing it.
 *
 * The caller must own @p nb exclusively (its head must not be shared:
 * other holders would keep pointing at the freed chain).  Use
 * nbuf_clone() when the chain may be shared.
 *
 * @param nb  Head of the chain to linearize.
 * @return New single-node head, or NULL if allocation fails (the
 *         original chain is then untouched).
 */
struct nbuf *nbuf_coalesce(struct nbuf *nb);

/** Total headroom available before payload. */
static inline uint16_t nbuf_headroom(const struct nbuf *nb)
{
	return (uint16_t)(nb->payload - nb->head);
}

/** Increment the reference count.  Use when multiple owners need to
 *  retain the same buffer (e.g. a tracked TCP segment that must survive
 *  past the TX path which also consumes a reference).  Referring a
 *  chain head pins the whole chain: nbuf_free() stops at the surviving
 *  head, and the links keep the successor nodes alive. */
static inline void nbuf_ref(struct nbuf *nb)
{
	if (nb != NULL)
		nb->ref++;
}

#ifdef __cplusplus
}
#endif

#endif /* NET_NBUF_H */
