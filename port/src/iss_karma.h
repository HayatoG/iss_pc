/* CUSA00223 01.07. The switcher uses game functions, never save-file offsets. */
#ifndef ISS_KARMA_H
#define ISS_KARMA_H
#include <stdint.h>
#include <string.h>
#include "iss_karma_shards.h"
#define ISS_KARMA_SITE 0x14d6f0u
#define ISS_KARMA_STOLEN 17u
#define ISS_KARMA_BRIDGE_MAX 1024u
#define ISS_KARMA_ATTRIBUTES 0xefacf8u
#define ISS_KARMA_SCORE_SETTER 0x1e4040u
#define ISS_KARMA_POWER_SETTER 0x1e2f10u
typedef struct { int supported, ready, mode, side, rank, pending, error, grants; float score; int can_reset; float original_score; int original_side, original_rank; int shards, remaining_cost, bonus_shards, shard_error, enabled, rollback_count, rollback_error; } IssKarmaStatus;
#define ISS_KARMA_SNAPSHOT_COUNT 130u
typedef struct { float score; int32_t side,rank; uint32_t flags[ISS_KARMA_SNAPSHOT_COUNT],added[ISS_KARMA_SNAPSHOT_COUNT]; } IssKarmaSnapshot;
typedef struct { uint32_t before_flags; int32_t cost,natural_paid,charged,sequence; } IssPurchaseUndo;
typedef struct { int32_t active,anchor_side,anchor_rank,order,reset_phase,before_balance,target_balance; IssPurchaseUndo entries[ISS_KARMA_SNAPSHOT_COUNT]; } IssPurchaseJournal;
/* Requests: 1 True Hero, 2 Infamous, 3 restore original karma and assisted purchases. */
#ifdef __cplusplus
extern "C" {
#endif
/* Store API: load returns 1 present, 0 absent, -1 invalid/unreadable; save 1 success. */
void runtime_karma_load_begin(void);
void iss_karma_save_open(int fd,int writing,uint64_t length);
void iss_karma_save_part(int fd,const void* bytes,int64_t offset,int64_t size,int writing);
void iss_karma_save_close(int fd);
int iss_karma_binding_poll(float score,int side,int rank,int shards);
int iss_karma_binding_ready(void);
const char* iss_karma_binding_problem(void);
const char* iss_karma_profile_token(void);
const char* iss_karma_profile_name(void);
int iss_karma_profile_can_capture(void);
int iss_karma_profile_can_replace(void);
int iss_karma_profile_request_capture(const char* token,const char* name,int replace);
int iss_karma_profile_capture_pending(void);
int iss_karma_profile_capture(const IssKarmaSnapshot* value,int shards);
int iss_karma_profile_capture_result(void);
int iss_karma_profile_rename(const char* token,const char* name);
int iss_karma_purchase_load(IssPurchaseJournal *out);
int iss_karma_purchase_save(const IssPurchaseJournal *journal);
void __attribute__((ms_abi)) runtime_karma_purchase_event(void *wrapper,int unused,uint64_t ignored);
int iss_karma_shard_load(IssShardLedger *out);
int iss_karma_shard_save(const IssShardLedger *ledger);
void __attribute__((ms_abi)) runtime_karma_shard_event(void *attrs,int next,uint64_t reason);
int iss_karma_snapshot_load(IssKarmaSnapshot *out);
int iss_karma_snapshot_save(const IssKarmaSnapshot *snapshot);
void runtime_karma_attach(unsigned char *image);
void runtime_karma_compatibility_failure(int code);
const char *runtime_karma_compatibility_reason(void);
void runtime_karma_request(int mode);
void runtime_karma_set_enabled(int enabled);
void runtime_karma_status(IssKarmaStatus *out);
void __attribute__((ms_abi)) runtime_karma_tick(void);
#ifdef __cplusplus
}
#endif
#include "iss_gameplay.h"
#define iss_karma_jump iss_gameplay_jump
#define iss_karma_bridge_ex iss_gameplay_bridge_ex
#define iss_karma_bridge iss_gameplay_bridge
#endif
