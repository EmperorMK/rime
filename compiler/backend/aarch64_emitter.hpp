#pragma once

#include "compiler/backend/mir_backend.hpp"
#include "compiler/backend/runtime_options.hpp"
#include "compiler/backend/native_debug.hpp"

#include <cstdint>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace rime {
namespace a64 {

bool is_integer_kind(TypeKind k);
bool is_signed_kind(TypeKind k);
bool is_float_kind(TypeKind k);
bool is_aggregate_kind(TypeKind k);
int align_up(int v, int a);

struct Layout {
    uint32_t size = 0;
    uint32_t align = 1;
};

class Layouts {
public:
    explicit Layouts(const SemanticInfo& sem) : sem_(sem) {}
    Layout of(TypeId t);
    uint32_t field_offset(TypeId t, const std::string& name);
    uint32_t enum_payload_offset(TypeId t, const std::string& field_name);
    uint32_t option_value_offset(TypeId t);
    uint32_t result_data_offset(TypeId t);

private:
    Layout compute(TypeId t);

    const SemanticInfo& sem_;
    std::map<TypeId, Layout> memo_;
    std::map<TypeId, std::map<std::string, uint32_t>> field_offsets_;
    std::map<TypeId, uint32_t> enum_union_offsets_;
    std::map<TypeId, uint32_t> option_value_;
    std::map<TypeId, uint32_t> result_data_;
};

int param_slot_size(TypeId t, Layouts& layouts, const SemanticInfo& sem);
std::vector<int> param_offsets(const FnSig& sig, Layouts& layouts, const SemanticInfo& sem);

class FnEmitter {
public:
    FnEmitter(const MirFn& fn, const SemanticInfo& sem, Layouts& layouts,
              std::ostringstream& text, std::ostringstream& rodata,
              std::map<std::string, std::string>& str_labels,
              size_t& str_counter, const MirProgram& prog,
              NativeTargetOS target_os = NativeTargetOS::Linux,
              SchedulerMode scheduler_mode = SchedulerMode::Pthread);

    bool ok() const { return ok_; }
    const std::string& error() const { return error_; }
    NativeDebugFn debug_entry() const;
    void emit();

private:
    bool fail(const std::string& msg);

    TypeKind kind_of(TypeId t) const;
    std::string bb_label(BlockId id) const;
    std::string ret_label() const;
    std::string new_label(const std::string& prefix);
    std::string str_label_for(const std::string& raw);

    void emit_mov_imm(const std::string& reg, uint64_t value);
    void emit_addr_dist(const std::string& reg, int dist);
    void emit_add_imm(const std::string& reg, int imm);
    bool allocate_slots();
    void emit_prologue();

    int scratch_dist(int idx) const;
    void store_scratch(int idx, const std::string& reg);
    void load_scratch(int idx, const std::string& reg);
    void store_scratch_float(int idx, TypeKind k);
    void load_scratch_float(int idx, TypeKind k, const std::string& vreg);

    void canonicalize(const std::string& reg, TypeKind k);
    void load_scalar_at(const std::string& addr, int off, TypeKind k);
    void store_scalar_at(const std::string& addr, int off, TypeKind k);

    int value_bytes(TypeId t) const;
    bool place_type(const MirPlace& p, TypeId& out);
    bool emit_place_addr(const MirPlace& p, const std::string& reg);
    void copy_bytes(const std::string& src, int src_off,
                     const std::string& dst, int dst_off, int size);
    void zero_bytes(const std::string& base, int off, int size);

    void load_place_value(const MirPlace& p);
    bool store_place_value(const MirPlace& p);
    bool eval_operand(const MirOperand& op);
    bool emit_const(const MirConst& c);

    bool emit_binary_int(BinOp op, TypeKind opk);
    bool emit_binary_float(BinOp op, TypeKind opk);
    bool emit_unary(UnOp op, TypeKind k);
    bool emit_cast(TypeKind from, TypeKind to);
    bool emit_print(const MirStmt& st);

    bool assign_operand_to_place(TypeId t, const MirPlace& dest, int extra_off,
                                  const MirOperand& op);
    bool assign_operand_to_argblock(TypeId t, int off, const MirOperand& op);
    bool emit_constructor(const MirStmt& st);
    bool emit_str_intrinsic_assign(const MirStmt& st, bool& handled);
    bool emit_container_intrinsic_assign(const MirStmt& st, bool& handled);
    bool emit_stmt(const MirStmt& st);
    bool emit_term(const MirTerminator& t);
    bool emit_call(const MirTerminator& t);

    const MirFn& fn_;
    const SemanticInfo& sem_;
    Layouts& layouts_;
    std::ostringstream& text_;
    std::ostringstream& rodata_;
    std::map<std::string, std::string>& str_labels_;
    size_t& str_counter_;
    NativeTargetOS target_os_;
    const MirProgram& prog_;
    SchedulerMode sched_ = SchedulerMode::Pthread;
    uint32_t last_loc_line_ = 0;
    uint32_t last_loc_col_ = 0;

    bool ok_ = true;
    std::string error_;

    std::vector<int> slot_; // distance below x29 to byte 0 of each local
    int frame_bytes_ = 0;
    int scratch_base_ = 0;
    int arg_base_ = 0;
    int ret_base_ = 0;
    int arg_ptr_slot_ = 0;
    int ret_ptr_slot_ = 0;
    size_t local_label_ = 0;
};

} // namespace a64
} // namespace rime
