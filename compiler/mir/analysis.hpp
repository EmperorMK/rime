#pragma once

#include "compiler/mir/mir.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace rime {

// Dense bit set indexed by LocalId. LocalIds are dense sequential indices
// assigned by MirFn::add_local, so this is a compact replacement for
// std::unordered_set<LocalId> in dataflow analyses.
class LocalBitSet {
public:
    LocalBitSet() = default;
    explicit LocalBitSet(size_t size);

    void resize(size_t size);
    size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }

    void set(LocalId id);
    void clear(LocalId id);
    bool test(LocalId id) const;
    bool any() const;
    size_t count() const;

    void or_with(const LocalBitSet& other);
    void subtract(const LocalBitSet& other);

    bool operator==(const LocalBitSet& other) const;
    bool operator!=(const LocalBitSet& other) const { return !(*this == other); }

    // Set bits in ascending LocalId order.
    std::vector<LocalId> values() const;

private:
    size_t size_ = 0;
    std::vector<uint64_t> words_;
};

// Operand/rvalue effects used by both liveness and future optimization passes.
// Operands of kind Copy/Move/AddrOf reference their base place local. AddrOf
// also marks the local address-taken and conservatively records a definition,
// since the callee or spawned task may write through the address.
bool mir_rvalue_uses_a(MirRvalueKind kind);
bool mir_rvalue_uses_b(MirRvalueKind kind);
bool mir_rvalue_uses_c(MirRvalueKind kind);

void collect_mir_operand_effects(const MirOperand& op,
                                  LocalBitSet& uses,
                                  LocalBitSet& defs,
                                  LocalBitSet* address_taken = nullptr);
void collect_mir_rvalue_effects(const MirRvalue& rv,
                                 LocalBitSet& uses,
                                 LocalBitSet& defs,
                                 LocalBitSet* address_taken = nullptr);
void collect_mir_stmt_effects(const MirStmt& st,
                               LocalBitSet& uses,
                               LocalBitSet& defs,
                               LocalBitSet* address_taken = nullptr);
void collect_mir_term_effects(const MirTerminator& term,
                               LocalBitSet& uses,
                               LocalBitSet& defs,
                               LocalBitSet* address_taken = nullptr);

// Use/def and liveness for a single MIR instruction. "uses" are locals read by
// the instruction before being defined by it; "defs" are locals written by it.
// "live_before"/"live_after" are the backward dataflow live sets at the
// instruction boundary.
struct MirInstAnalysis {
    LocalBitSet uses;
    LocalBitSet defs;
    LocalBitSet live_before;
    LocalBitSet live_after;
};

struct MirBlockAnalysis {
    // Upward-exposed uses and all definitions in the block, respectively.
    LocalBitSet uses;
    LocalBitSet defs;
    LocalBitSet live_in;
    LocalBitSet live_out;

    std::vector<BlockId> successors;
    std::vector<BlockId> predecessors;

    // One entry per MirStmt, in block order, plus the terminating instruction.
    std::vector<MirInstAnalysis> stmts;
    MirInstAnalysis term;
};

// Liveness at a function-call site. The call is represented by a MirTermKind::Call
// terminator; statement_index == block.stmts.size() and is_terminator is true.
struct MirCallLiveness {
    BlockId block = kInvalidMirId;
    size_t statement_index = 0;
    bool is_terminator = true;
    LocalBitSet live_before;
    LocalBitSet live_after;
};

struct MirFnAnalysis {
    size_t local_count = 0;
    // Indexed by BlockId; dead blocks (alive == false) are present but left empty.
    std::vector<MirBlockAnalysis> blocks;
    // Locals whose address is passed through MirOperandKind::AddrOf anywhere in
    // the function, including spawned-task captures.
    LocalBitSet address_taken;
    std::vector<MirCallLiveness> calls;
};

MirFnAnalysis analyze_mir(const MirFn& fn);

// True when any live MIR instruction uses an operation that the C99 scheduler
// isolates through its blocking worker pool (file/stdin/socket/TLS I/O). The
// native scheduler currently uses this to fall back to C99 until native
// blocking adapters are implemented.
bool mir_program_uses_blocking_io(const MirProgram& prog);

} // namespace rime
