/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include "socket-owner-cache.hpp"
#include "wire-observer.h"
#include "x11-frames.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <string>
#include <vector>
#include <sys/types.h>

struct bpf_object;
struct bpf_link;
struct ring_buffer;

namespace td {

    struct EbpfWaylandTarget {
        pid_t    pid         = 0; // actual client process, never compositor
        uint64_t socketInode = 0; // accepted socket on compositor side
        uint64_t clientInode = 0; // exact connected application socket
        uint32_t keyboard    = 0; // wl_keyboard resource id in this client connection
        uint32_t serial      = 0;
        uint64_t generation  = 0; // changes on keyboard focus transitions
    };

    struct EbpfX11Target {
        pid_t                      pid         = 0;
        uint64_t                   socketInode = 0;
        uint64_t                   clientInode = 0;
        uint32_t                   window      = 0;
        uint32_t                   root        = 0;
        uint8_t                    extension   = 0; // 0 = core event; otherwise XInput2 extension opcode
        uint16_t                   sequence    = 0;
        uint64_t                   generation  = 0;
        std::vector<unsigned char> xiEvent;
    };

    struct FocusGenerationCounts {
        uint64_t waylandEnter = 0;
        uint64_t waylandLeave = 0;
        uint64_t waylandRecovered = 0;
        uint64_t x11FocusIn = 0;
        uint64_t x11FocusOut = 0;
        uint64_t x11KeyTarget = 0;
        uint64_t connectionLost = 0;
        uint64_t refreshError = 0;
        uint64_t keyboardPollError = 0;
        uint64_t wirePollError = 0;
    };

    // Aggregate observer telemetry.  No payload bytes, keycodes or app text
    // are recorded here; only counts and elapsed nanoseconds.
    struct ObserverStats {
        uint64_t              refreshWakesRequested = 0;
        uint64_t              refreshWakesDeadline  = 0;
        uint64_t              refreshRuns           = 0;
        uint64_t              refreshRetries        = 0;
        uint64_t              refreshFullScans      = 0;
        uint64_t              refreshTargetedScans  = 0;
        uint64_t              refreshOwnersCacheHits = 0;
        uint64_t              refreshListOwnersCalls = 0;
        uint64_t              refreshListOwnersNs    = 0;
        uint64_t              refreshDiagCalls       = 0;
        uint64_t              refreshDiagNs          = 0;
        uint64_t              refreshTotalNs         = 0;
        uint64_t              pollCalls              = 0;
        uint64_t              pollWithRecords        = 0;
        uint64_t              pollTimeouts           = 0;
        uint64_t              pollErrors             = 0;
        uint64_t              records                = 0;
        std::array<uint64_t, 8> recordsByKind{};
        uint64_t              waylandFrames          = 0;
        uint64_t              waylandKeyboardFrames  = 0;
        uint64_t              waylandDeferredFrames  = 0;
        uint64_t              callbackNs             = 0;
        uint64_t              parseNs                = 0;
        uint64_t clientParseNs = 0;
        uint64_t clientLockNs = 0;
        uint64_t serverParseNs = 0;
        uint64_t serverLockNs = 0;
        uint64_t connectNs = 0;
        uint64_t connectOwnerNs = 0;
        uint64_t refreshPendingNs = 0;
        uint64_t clientPayloadCopied = 0;
        uint64_t clientPayloadSkipped = 0;
        uint64_t              lostDrainCalls         = 0;
        uint64_t              lostDrainEmpty         = 0;
        uint64_t              lostDrainWithLoss      = 0;
        uint64_t              lostDrainEmptyNs       = 0;
        uint64_t              lostDrainLossNs        = 0;
        uint64_t              lostDrainSkipped       = 0;
        uint64_t              lostMapScans           = 0;
    };

    class EbpfWaylandObserver final {
      public:
        static EbpfWaylandObserver& instance();
        int                          prepare();
        int                          start();
        bool                         focused(EbpfWaylandTarget& result);
        bool                         stillFocused(const EbpfWaylandTarget& expected);
        // The X11 focused window is supplied by GetInputFocus; the socket owner
        // is determined solely by UNIX_DIAG_PEER and observed event delivery.
        bool focusedX11(uint32_t window, uint32_t root, uint8_t xiExtension, EbpfX11Target& result);
        bool stillFocusedX11(const EbpfX11Target& expected);
        // Family of the connection whose server-side socket has this inode:
        // 0 unknown, TD_EBPF_FAMILY_WAYLAND, TD_EBPF_FAMILY_X11. Used to
        // classify sockets inherited through WAYLAND_SOCKET that never went
        // through a connect() the daemon could observe.
        uint32_t familyForInode(uint64_t inode);
        // Monotonic epoch bumped whenever the focused Wayland or X11 target
        // changes.  The daemon publishes it to the addon so a request can be
        // rejected if focus moved between submission and execution.
        uint64_t focusGeneration(FocusGenerationCounts* counts = nullptr);
        // Kernel-side drain observation: true when the client has read every
        // byte the compositor sent and the stream ends on a message boundary.
        bool nativeDrained(uint64_t clientInode, std::string* reason = nullptr);
        bool waitForDrain(uint64_t clientInode, std::chrono::milliseconds budget, std::string* reason);
        // Wayland xdg_toplevel.set_app_id observed on the client socket.
        std::string appIdForClientInode(uint64_t clientInode);
        // app_id of the currently focused Wayland client (empty if unknown).
        std::string focusedAppId();
        void bindSessionWake(int ipc, uint32_t* sequence);
        void watchDisplayAccepter(int32_t pid);
        bool sessionDisconnected() const;
        // Account for bytes injected through SOCKMAP so nativeDrained waits
        // for the client to consume them before the next burst.
        void noteInjectedBytes(uint64_t clientInode, size_t bytes);
        // Register/unregister a client socket inode for read-byte accounting.
        void trackClientInode(uint64_t clientInode, int32_t pid = 0, uint64_t cookie = 0);
        void untrackClientInode(uint64_t clientInode);
        // Remove the capture entry the BPF connect hook created for a peer
        // that is not a focus target (excluded pid or not the display server).
        void discardConnect(uint64_t clientInode, int32_t pid);
        // Record the inode of the display server's accepted socket for this
        // client (read from the server's fd table by the fd source).  It is
        // the ground truth when the compositor is not dumpable.
        void noteAcceptedInode(uint64_t clientInode, uint64_t acceptedInode);
        // True for pids whose display connections are never focus targets.
        bool isExcludedClientPid(int32_t pid) const;
        // Exclude the addon host (fcitx5) from focus candidates.  After the
        // daemon migration getpid() is the daemon, not fcitx5.
        void setExcludedPid(pid_t pid);
        // The peer pid of a reported display socket is the compositor or X11
        // server.  Learned from SO_PEERCRED on the received FD; no libwayland
        // uprobe or private struct layout is involved.
        void noteServerPid(pid_t pid, bool isX11);
        // Create the connection immediately when the fd source reports a display
        // socket, without waiting for the periodic /proc refresh.
        void noteClientSocket(uint64_t clientInode, int32_t pid, bool isX11);
        // True once the worker has completed its first connection refresh:
        // the UNIX_DIAG table and the focus cache are populated.
        bool refreshedOnce();
        // Snapshot of aggregate observer counters (safe to call while running).
        ObserverStats stats() const;
        void stop();

        EbpfWaylandObserver(const EbpfWaylandObserver&)            = delete;
        EbpfWaylandObserver& operator=(const EbpfWaylandObserver&) = delete;
        EbpfWaylandObserver(EbpfWaylandObserver&&)                 = delete;
        EbpfWaylandObserver& operator=(EbpfWaylandObserver&&)      = delete;

      private:
        EbpfWaylandObserver();
        ~EbpfWaylandObserver();

        enum class PeerCheck { Confirmed, Pending, Rejected };
        // Verify that the peer of `clientInode` is an accepted socket of the
        // chosen display server.  Pending means "not verifiable yet": the
        // compositor may not have called accept() (SOCK_DIAG reports no peer
        // until then) or the non-dumpable server's accepted inode has not
        // been reported by the fd source yet.
        PeerCheck checkPeerSocket(uint64_t clientInode, bool isX11, uint64_t& serverInode, const char** reason);
        void      queueConnect(uint64_t clientInode, int32_t pid, bool isX11);
        void      verifyPendingConnects();
        struct PendingConnect {
            int32_t                               pid   = 0;
            bool                                  isX11 = false;
            bool                                  tracked = false;
            std::chrono::steady_clock::time_point since{};
        };

        struct PendingWire {
            uint32_t objectId   = 0;
            uint32_t opcode     = 0;
            uint32_t serial     = 0;
            uint32_t format     = 0;
            uint32_t keymapSize = 0;
        };
        friend struct ObserverProtocolTest;
        struct Connection {
            uint32_t                   pid              = 0;
            bool                       isX11            = false;
            uint32_t                   lastX11Window    = 0;
            uint32_t                   lastX11Root      = 0;
            uint8_t                    lastX11Extension = 0;
            uint16_t                   lastX11Sequence  = 0;
            std::vector<unsigned char> lastXiEvent;
            uint64_t                   lastX11KeyboardNs = 0;
            uint64_t                   lastX11Generation = 0;
            bool                       boundaryKnown     = true;
            bool                       atBoundary        = true;
            uint64_t                   lastBytesNs       = 0;
            uint64_t                   injectedBytes     = 0;
            uint64_t                   clientInode       = 0;
            X11Frames                  x11Frames;
            std::vector<unsigned char> rx;
            std::vector<unsigned char> resync;
            std::deque<PendingWire>    pendingWire;
            uint32_t                   keyboardObjectId = 0;
            uint32_t                   keymapFormat     = 0;
            uint32_t                   keymapSize       = 0;
            bool                       keymapKnown      = false;
            std::chrono::steady_clock::time_point missingSince{};

            bool promoteToScannedX11(const Connection& previous) {
                if (!isX11 || previous.isX11)
                    return false;

                // X11 framing requires its initial setup packet. A stream
                // already consumed as Wayland cannot safely start mid-frame.
                boundaryKnown    = boundaryKnown && previous.boundaryKnown && previous.lastBytesNs == 0;
                atBoundary       = false;
                keymapKnown      = false;
                keyboardObjectId = 0;
                keymapFormat     = 0;
                keymapSize       = 0;
                lastBytesNs      = previous.lastBytesNs;
                return true;
            }
        };
        struct ClientParser {
            uint32_t      remaining    = 0;
            uint32_t      header_len   = 0;
            unsigned char header[8]    = {};
            uint32_t      object_id    = 0;
            uint32_t      opcode       = 0xFFFFFFFFU;
            uint32_t      size         = 0;
            uint32_t      payload_len  = 0;
            uint32_t      payload_limit = 0;
            unsigned char payload[256] = {};
            uint32_t      seat_ids[4]  = {};
            uint32_t      seat_count   = 0;
            uint32_t      primaryKeyboard = 0;
            uint32_t      xdg_wm_base_ids[4] = {};
            uint32_t      xdg_wm_base_count  = 0;
            uint32_t      xdg_surface_ids[16] = {};
            uint32_t      xdg_surface_count   = 0;
            uint32_t      xdg_toplevel_ids[16] = {};
            uint32_t      xdg_toplevel_count   = 0;
            char          app_id[128] = {};
            uint64_t      lastUsed     = 0;
        };
        int               initialize();
        void              run();
        void              refreshLoop();
        void              requestRefresh();
        void              wakeRefreshLocked();
        void              wakeSession() const;
        void              notifyDrain(uint64_t inode);
        void              noteSocketClose(const td_wire_close_event& event);
        void              retireSocketClose(const td_wire_close_event& event);
        bool              refreshConnections();
        void              onObservation(const td_wire_event& event);
        void              onBytes(const td_wire_event& event);
        void              onX11Bytes(Connection& conn, const td_wire_event& event);
        void              setBaselineLocked(uint64_t serverInode, uint64_t clientInode);
        void              watchPid(pid_t pid);
        void              watchDescendants(pid_t root);
        void              processWaylandBytes(uint64_t inode, Connection& conn, int32_t tgid, const unsigned char* data, size_t length);
        bool              tryProtocolResyncLocked(uint64_t inode, Connection& conn);
        void              processClientBytes(uint64_t clientInode, int32_t tgid, const unsigned char* data, size_t length);
        void              retireKeyboardLocked(uint64_t clientInode, uint32_t objectId);
        struct ProcessWatch;
        bool              reapExitedProcess(const std::shared_ptr<ProcessWatch>& watch);
        bool              untrackClientInodeIf(uint64_t inode, const ProcessWatch* expected, uint64_t* retiredCookie = nullptr,
                                               const std::chrono::steady_clock::time_point* lastSeen = nullptr, uint64_t expectedCookie = 0);
        void              applyKeyboardMessageLocked(uint64_t inode, Connection& conn, uint32_t objectId, uint32_t opcode, uint32_t serial, uint32_t format, uint32_t keymapSize);
        void              recoverFocusLocked(uint64_t inode, Connection& conn, uint32_t objectId, uint32_t serial);
        void              applyPendingWireLocked(uint64_t inode, Connection& conn);
        // Bytes captured before the connection was identified are fed into the
        // connection state under mutex_, before the live path can see it.
        void              replayUnknownBytesLocked(uint64_t serverInode, Connection& conn, int32_t tgid, bool overflow, const std::vector<unsigned char>& data);
        static int        ringCallback(void* context, void* data, size_t size);

        uint64_t bumpFocusLocked(uint64_t FocusGenerationCounts::*reason);

        std::mutex        mutex_;
        std::mutex        trackMutex_;
        std::thread       worker_;
        std::thread       refreshThread_;
        std::atomic<bool> stop_{false};
        int               sessionFd_ = -1; // Borrowed until stop() joins.
        uint32_t*         sessionWake_ = nullptr;
        std::atomic<bool> sessionDisconnected_{false};
        // Bumped after every connection refresh; the daemon waits for the
        // first one so its first emit does not race the initial UNIX_DIAG
        // scan.
        std::atomic<uint64_t>                    refreshCount_{0};
        int                                      refreshRetries_ = 0;
        uint64_t retryPendingCount_ = 0;
        uint64_t retryAbsentSkipped_ = 0;
        uint64_t retryNoPeerCount_ = 0;
        uint64_t retryOtherCount_ = 0;
        // Written by their respective observer threads and read after join.
        uint64_t ringCpuNs_ = 0;
        uint64_t refreshEventCpuNs_ = 0;
        uint64_t refreshRetryCpuNs_ = 0;
        uint64_t refreshWatchdogCpuNs_ = 0;
        uint64_t refreshReapCpuNs_ = 0;
        uint64_t refreshReapRuns_ = 0;
        uint64_t pidfdReadyCount_ = 0;
        uint64_t pidTargetsRetired_ = 0;
        uint64_t absentTargetsRetired_ = 0;
        uint64_t closeTargetsRetired_ = 0;
        uint64_t closeRecoveryRuns_ = 0;
        int closeWatchesFd_ = -1;
        int ringStopFd_ = -1;
        int drainWatchFd_ = -1;
        int acceptWatchFd_ = -1;
        bool controlRing_ = false;
        uint64_t acceptWakeCount_ = 0;
        uint64_t drainWakeCount_ = 0;
        uint64_t controlWakeCount_ = 0;
        uint64_t connectOwnerBatches_ = 0;
        uint64_t connectOwnerRequests_ = 0;
        uint64_t largestOwnerBatch_ = 0;
        std::mutex drainMutex_;
        std::condition_variable drainCv_;
        std::atomic<uint64_t> drainInode_{0};
        uint64_t drainSequence_ = 0;
        const uint64_t* closeLossesMapped_ = nullptr;
        std::atomic<bool> closeWatchDegraded_{false};
        bpf_object*                              object_         = nullptr;
        ring_buffer*                             ring_           = nullptr;
        std::vector<bpf_link*>                   links_;
        int                                      watcherFd_        = -1;
        int                                      lostFd_           = -1;
        int                                      lostReasonsFd_    = -1;
        int                                      sentBytesFd_      = -1;
        int                                      readBytesFd_      = -1;
        int                                      trackedInodesFd_  = -1;
        int                                      trackedTgidsFd_   = -1;
        int                                      trackedServersFd_ = -1;
        int                                      clientCaptureFd_  = -1;
        int                                      displayPathsFd_   = -1;
        int                                      lostEventsFd_     = -1;
        int                                      wireBoundariesFd_ = -1;
        int                                      wireWriterTidFd_  = -1;
        int                                      wireFilteredFd_   = -1;
        const uint64_t*                          lostEventsMapped_ = nullptr;
        pid_t                                    compositor_       = 0;
        pid_t                                    x11Server_        = 0;
        uint64_t                                 lostCount_        = 0;
        uint64_t                                 focusGeneration_  = 0;
        FocusGenerationCounts                    focusCounts_;
        EbpfWaylandTarget                       focused_;
        std::unordered_map<uint64_t, Connection> connections_;
        struct UnknownBytes {
            int32_t                    tgid     = 0;
            bool                       overflow = false;
            std::vector<unsigned char> data;
        };
        std::unordered_map<uint64_t, UnknownBytes> unknownBytes_;
        std::unordered_map<uint64_t, ClientParser> clientParsers_;
        std::mutex                                 refreshMutex_;
        int                                        refreshWakeFd_ = -1;
        bool                                       refreshRequested_ = false;
        bool                                       closeReconcileRequested_ = false;
        std::vector<td_wire_close_event>            closedSockets_;
        bool                                       refreshRetryPending_ = false;
        std::chrono::steady_clock::time_point      nextFullScan_{};
        std::chrono::steady_clock::time_point      refreshFollowup_{};
        observer_owners::Snapshot                  refreshOwners_;
        std::atomic<pid_t>                         excludedPid_{0};
        std::unordered_set<uint64_t>               trackedClientInodes_;
        std::unordered_map<uint64_t, int32_t>      trackedClientPids_;
        std::unordered_map<int32_t, std::weak_ptr<ProcessWatch>> processWatches_;
        std::unordered_map<uint64_t, std::shared_ptr<ProcessWatch>> inodeWatches_;
        std::unordered_map<uint64_t, uint64_t> trackedTargetCookies_;
        std::unordered_map<uint64_t, std::chrono::steady_clock::time_point> trackedClientLastSeen_;
        std::unordered_map<uint64_t, PendingConnect> pendingConnects_;
        std::unordered_map<uint64_t, uint64_t>       acceptedInodes_;
        std::unordered_set<uint64_t>               trackedServerInodes_;
        std::unordered_set<uint64_t>               baselineSet_;
        std::unordered_set<uint64_t>               boundaryLost_;

        const bool statsEnabled_;

        std::atomic<uint64_t> statRefreshWakesRequested_{0};
        std::atomic<uint64_t> statRefreshWakesDeadline_{0};
        std::atomic<uint64_t> statRefreshRuns_{0};
        std::atomic<uint64_t> statRefreshRetries_{0};
        std::atomic<uint64_t> statRefreshFullScans_{0};
        std::atomic<uint64_t> statRefreshTargetedScans_{0};
        std::atomic<uint64_t> statRefreshOwnersCacheHits_{0};
        std::atomic<uint64_t> statRefreshListOwnersCalls_{0};
        std::atomic<uint64_t> statRefreshListOwnersNs_{0};
        std::atomic<uint64_t> statRefreshDiagCalls_{0};
        std::atomic<uint64_t> statRefreshDiagNs_{0};
        std::atomic<uint64_t> statRefreshTotalNs_{0};
        std::atomic<uint64_t> statPollCalls_{0};
        std::atomic<uint64_t> statPollWithRecords_{0};
        std::atomic<uint64_t> statPollTimeouts_{0};
        std::atomic<uint64_t> statPollErrors_{0};
        std::atomic<uint64_t> statRecords_{0};
        std::atomic<uint64_t> statWaylandFrames_{0};
        std::atomic<uint64_t> statWaylandKeyboardFrames_{0};
        std::atomic<uint64_t> statWaylandDeferredFrames_{0};
        std::array<std::atomic<uint64_t>, 8> statRecordsByKind_{};
        std::atomic<uint64_t> statCallbackNs_{0};
        std::atomic<uint64_t> statParseNs_{0};
        std::atomic<uint64_t> statClientParseNs_{0};
        std::atomic<uint64_t> statClientLockNs_{0};
        std::atomic<uint64_t> statServerParseNs_{0};
        std::atomic<uint64_t> statServerLockNs_{0};
        std::atomic<uint64_t> statConnectNs_{0};
        std::atomic<uint64_t> statConnectOwnerNs_{0};
        std::atomic<uint64_t> statRefreshPendingNs_{0};
        std::atomic<uint64_t> statClientPayloadCopied_{0};
        std::atomic<uint64_t> statClientPayloadSkipped_{0};
        std::atomic<uint64_t> statLostDrainCalls_{0};
        std::atomic<uint64_t> statLostDrainEmpty_{0};
        std::atomic<uint64_t> statLostDrainWithLoss_{0};
        std::atomic<uint64_t> statLostDrainEmptyNs_{0};
        std::atomic<uint64_t> statLostDrainLossNs_{0};
        std::atomic<uint64_t> statLostDrainSkipped_{0};
        std::atomic<uint64_t> statLostMapScans_{0};
    };
} // namespace td
