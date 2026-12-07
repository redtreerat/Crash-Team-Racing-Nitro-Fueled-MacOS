// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <span>
#include <type_traits>
#include <utility>
#include <vector>
#include <magic_enum/magic_enum.hpp>

#include "common/assert.h"
#include "common/func_traits.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/backend/spirv/emit_spirv_instructions.h"
#include "shader_recompiler/backend/spirv/spirv_emit_context.h"
#include "shader_recompiler/frontend/translate/translate.h"
#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/runtime_info.h"

namespace Shader::Backend::SPIRV {
namespace {

static constexpr spv::ExecutionMode GetInputPrimitiveType(AmdGpu::PrimitiveType type) {
    switch (type) {
    case AmdGpu::PrimitiveType::PointList:
        return spv::ExecutionMode::InputPoints;
    case AmdGpu::PrimitiveType::LineList:
    case AmdGpu::PrimitiveType::LineStrip:
        return spv::ExecutionMode::InputLines;
    case AmdGpu::PrimitiveType::TriangleList:
    case AmdGpu::PrimitiveType::TriangleStrip:
    case AmdGpu::PrimitiveType::RectList:
        return spv::ExecutionMode::Triangles;
    case AmdGpu::PrimitiveType::AdjTriangleList:
        return spv::ExecutionMode::InputTrianglesAdjacency;
    case AmdGpu::PrimitiveType::AdjLineList:
        return spv::ExecutionMode::InputLinesAdjacency;
    default:
        UNREACHABLE_MSG("Unknown input primitive type {}", u32(type));
    }
}

static constexpr spv::ExecutionMode GetOutputPrimitiveType(AmdGpu::GsOutputPrimitiveType type) {
    switch (type) {
    case AmdGpu::GsOutputPrimitiveType::PointList:
        return spv::ExecutionMode::OutputVertices;
    case AmdGpu::GsOutputPrimitiveType::LineStrip:
        return spv::ExecutionMode::OutputLineStrip;
    case AmdGpu::GsOutputPrimitiveType::TriangleStrip:
        return spv::ExecutionMode::OutputTriangleStrip;
    default:
        UNREACHABLE_MSG("Unknown output primitive type {}", u32(type));
    }
}

template <auto func, typename... Args>
void SetDefinition(EmitContext& ctx, IR::Inst* inst, Args... args) {
    inst->SetDefinition<Id>(func(ctx, std::forward<Args>(args)...));
}

template <typename ArgType>
ArgType Arg(EmitContext& ctx, const IR::Value& arg) {
    if constexpr (std::is_same_v<ArgType, Id>) {
        return ctx.Def(arg);
    } else if constexpr (std::is_same_v<ArgType, const IR::Value&>) {
        return arg;
    } else if constexpr (std::is_same_v<ArgType, u32>) {
        return arg.U32();
    } else if constexpr (std::is_same_v<ArgType, u64>) {
        return arg.U64();
    } else if constexpr (std::is_same_v<ArgType, bool>) {
        return arg.U1();
    } else if constexpr (std::is_same_v<ArgType, IR::Attribute>) {
        return arg.Attribute();
    } else if constexpr (std::is_same_v<ArgType, IR::ScalarReg>) {
        return arg.ScalarReg();
    } else if constexpr (std::is_same_v<ArgType, IR::VectorReg>) {
        return arg.VectorReg();
    } else if constexpr (std::is_same_v<ArgType, const char*>) {
        return arg.StringLiteral();
    } else if constexpr (std::is_same_v<ArgType, IR::Patch>) {
        return arg.Patch();
    }
    UNREACHABLE();
}

template <auto func, bool is_first_arg_inst, size_t... I>
void Invoke(EmitContext& ctx, IR::Inst* inst, std::index_sequence<I...>) {
    using Traits = Common::FuncTraits<decltype(func)>;
    if constexpr (std::is_same_v<typename Traits::ReturnType, Id>) {
        if constexpr (is_first_arg_inst) {
            SetDefinition<func>(
                ctx, inst, inst,
                Arg<typename Traits::template ArgType<I + 2>>(ctx, inst->Arg(I))...);
        } else {
            SetDefinition<func>(
                ctx, inst, Arg<typename Traits::template ArgType<I + 1>>(ctx, inst->Arg(I))...);
        }
    } else {
        if constexpr (is_first_arg_inst) {
            func(ctx, inst, Arg<typename Traits::template ArgType<I + 2>>(ctx, inst->Arg(I))...);
        } else {
            func(ctx, Arg<typename Traits::template ArgType<I + 1>>(ctx, inst->Arg(I))...);
        }
    }
}

template <auto func>
void Invoke(EmitContext& ctx, IR::Inst* inst) {
    using Traits = Common::FuncTraits<decltype(func)>;
    static_assert(Traits::NUM_ARGS >= 1, "Insufficient arguments");
    if constexpr (Traits::NUM_ARGS == 1) {
        Invoke<func, false>(ctx, inst, std::make_index_sequence<0>{});
    } else {
        using FirstArgType = typename Traits::template ArgType<1>;
        static constexpr bool is_first_arg_inst = std::is_same_v<FirstArgType, IR::Inst*>;
        using Indices = std::make_index_sequence<Traits::NUM_ARGS - (is_first_arg_inst ? 2 : 1)>;
        Invoke<func, is_first_arg_inst>(ctx, inst, Indices{});
    }
}

void EmitInst(EmitContext& ctx, IR::Inst* inst) {
    switch (inst->GetOpcode()) {
#define OPCODE(name, result_type, ...)                                                             \
    case IR::Opcode::name:                                                                         \
        return Invoke<&Emit##name>(ctx, inst);
#include "shader_recompiler/ir/opcodes.inc"
#undef OPCODE
    }
    UNREACHABLE_MSG("Invalid opcode {}", inst->GetOpcode());
}

Id TypeId(const EmitContext& ctx, IR::Type type) {
    switch (type) {
    case IR::Type::U1:
        return ctx.U1[1];
    case IR::Type::U32:
        return ctx.U32[1];
    case IR::Type::U32x2:
        return ctx.U32[2];
    case IR::Type::U32x3:
        return ctx.U32[3];
    case IR::Type::U32x4:
        return ctx.U32[4];
    case IR::Type::F32:
        return ctx.F32[1];
    case IR::Type::U64:
        return ctx.U64;
    default:
        UNREACHABLE_MSG("Phi node type {}", type);
    }
}

void Traverse(EmitContext& ctx, const IR::Program& program) {
    IR::Block* current_block{};
    for (const IR::AbstractSyntaxNode& node : program.syntax_list) {
        switch (node.type) {
        case IR::AbstractSyntaxNode::Type::Block: {
            const Id label{node.data.block->Definition<Id>()};
            if (current_block) {
                ctx.OpBranch(label);
            }
            current_block = node.data.block;
            ctx.AddLabel(label);
            for (IR::Inst& inst : node.data.block->Instructions()) {
                EmitInst(ctx, &inst);
            }
            ctx.first_to_last_label_map[label.value] = ctx.last_label;
            break;
        }
        case IR::AbstractSyntaxNode::Type::If: {
            const Id if_label{node.data.if_node.body->Definition<Id>()};
            const Id endif_label{node.data.if_node.merge->Definition<Id>()};
            ctx.OpSelectionMerge(endif_label, spv::SelectionControlMask::MaskNone);
            ctx.OpBranchConditional(ctx.Def(node.data.if_node.cond), if_label, endif_label);
            break;
        }
        case IR::AbstractSyntaxNode::Type::Loop: {
            const Id body_label{node.data.loop.body->Definition<Id>()};
            const Id continue_label{node.data.loop.continue_block->Definition<Id>()};
            const Id endloop_label{node.data.loop.merge->Definition<Id>()};

            ctx.OpLoopMerge(endloop_label, continue_label, spv::LoopControlMask::MaskNone);
            ctx.OpBranch(body_label);
            break;
        }
        case IR::AbstractSyntaxNode::Type::Break: {
            const Id break_label{node.data.break_node.merge->Definition<Id>()};
            const Id skip_label{node.data.break_node.skip->Definition<Id>()};
            ctx.OpBranchConditional(ctx.Def(node.data.break_node.cond), break_label, skip_label);
            break;
        }
        case IR::AbstractSyntaxNode::Type::EndIf:
            if (current_block) {
                ctx.OpBranch(node.data.end_if.merge->Definition<Id>());
            }
            break;
        case IR::AbstractSyntaxNode::Type::Repeat: {
            Id cond{ctx.Def(node.data.repeat.cond)};
            const Id loop_header_label{node.data.repeat.loop_header->Definition<Id>()};
            const Id merge_label{node.data.repeat.merge->Definition<Id>()};
            ctx.OpBranchConditional(cond, loop_header_label, merge_label);
            break;
        }
        case IR::AbstractSyntaxNode::Type::Return:
            ctx.OpReturn();
            break;
        case IR::AbstractSyntaxNode::Type::Unreachable:
            ctx.OpUnreachable();
            break;
        }
        if (node.type != IR::AbstractSyntaxNode::Type::Block) {
            current_block = nullptr;
        }
    }
}

u32 ComputeEmulatedGsMaxOutPrims(const RuntimeInfo& runtime_info, const IR::Program& program) {
    const u32 max_verts = std::max(1u, runtime_info.hw.gs.output_vertices);
    switch (runtime_info.hw.gs.out_primitive[0]) {
    case AmdGpu::GsOutputPrimitiveType::PointList:
        return max_verts;
    case AmdGpu::GsOutputPrimitiveType::LineStrip:
        return max_verts >= 2u ? max_verts - 1u : 1u;
    case AmdGpu::GsOutputPrimitiveType::TriangleStrip: {
        bool any_emit = false;
        bool all_single_tri = true;
        for (const IR::Block* block : program.blocks) {
            u32 verts_in_block = 0;
            u32 verts_since_cut = 0;
            for (const IR::Inst& inst : block->Instructions()) {
                if (inst.GetOpcode() == IR::Opcode::EmitVertex) {
                    any_emit = true;
                    ++verts_in_block;
                    ++verts_since_cut;
                } else if (inst.GetOpcode() == IR::Opcode::EmitPrimitive) {
                    if (verts_since_cut > 3u) {
                        all_single_tri = false;
                    }
                    verts_since_cut = 0;
                }
            }
            if (verts_in_block > 0 && verts_since_cut > 0) {
                all_single_tri = false;
            }
        }
        if (any_emit && all_single_tri) {
            return std::max(1u, max_verts / 3u);
        }
        return std::max(1u, max_verts >= 2u ? max_verts - 2u : 1u);
    }
    default:
        return std::max(1u, max_verts);
    }
}

u32 EmulatedGsInputVertCount(AmdGpu::PrimitiveType type) {
    switch (type) {
    case AmdGpu::PrimitiveType::PointList:
        return 1u;
    case AmdGpu::PrimitiveType::LineList:
    case AmdGpu::PrimitiveType::LineStrip:
        return 2u;
    case AmdGpu::PrimitiveType::TriangleList:
    case AmdGpu::PrimitiveType::TriangleStrip:
    case AmdGpu::PrimitiveType::RectList:
        return 3u;
    case AmdGpu::PrimitiveType::AdjLineList:
        return 4u;
    case AmdGpu::PrimitiveType::AdjTriangleList:
        return 6u;
    default:
        return 3u;
    }
}

Id DefineEmulatedGsMain(EmitContext& ctx, const IR::Program& program) {
    const Id void_function{ctx.TypeFunction(ctx.void_id)};
    const Id gs_body_fn{
        ctx.OpFunction(ctx.void_id, spv::FunctionControlMask::MaskNone, void_function)};
    ctx.Name(gs_body_fn, "gs_body");
    for (IR::Block* const block : program.blocks) {
        block->SetDefinition(ctx.OpLabel());
    }
    Traverse(ctx, program);
    ctx.OpFunctionEnd();

    const Id main{ctx.OpFunction(ctx.void_id, spv::FunctionControlMask::MaskNone, void_function)};
    ctx.Name(main, "main");
    ctx.AddLabel();

    const Id u32_t = ctx.U32[1];
    const Id u1_t = ctx.U1[1];
    const Id gid = ctx.OpLoad(ctx.U32[3], ctx.global_invocation_id);
    const Id prim_id = ctx.OpCompositeExtract(u32_t, gid, 0u);
    const Id inst_id = ctx.OpCompositeExtract(u32_t, gid, 1u);
    const Id invoc_id = ctx.OpCompositeExtract(u32_t, gid, 2u);

    const auto load_param_vec = [&](u32 idx) {
        return ctx.OpLoad(ctx.U32[4],
                          ctx.OpAccessChain(ctx.esgs_params_ptr, ctx.esgs_params_buf,
                                            ctx.u32_zero_value, ctx.ConstU32(idx)));
    };
    const Id p0 = load_param_vec(0u);
    const Id p1 = load_param_vec(1u);
    const Id p2 = load_param_vec(2u);
    const Id p3 = load_param_vec(3u);

    const Id num_prims = ctx.OpCompositeExtract(u32_t, p0, 0u);
    const Id es_inst_stride = ctx.OpCompositeExtract(u32_t, p1, 2u);
    const Id es_max_verts = ctx.OpCompositeExtract(u32_t, p1, 3u);
    const Id is_indexed =
        ctx.OpINotEqual(u1_t, ctx.OpCompositeExtract(u32_t, p2, 0u), ctx.u32_zero_value);
    const Id is_u16 = ctx.OpIEqual(u1_t, ctx.OpCompositeExtract(u32_t, p2, 1u), ctx.u32_one_value);
    const Id first_index = ctx.OpCompositeExtract(u32_t, p2, 2u);
    const Id es_index_base = ctx.OpCompositeExtract(u32_t, p2, 3u);
    const Id prim_restart_en =
        ctx.OpINotEqual(u1_t, ctx.OpCompositeExtract(u32_t, p3, 1u), ctx.u32_zero_value);
    const Id prim_restart_idx = ctx.OpCompositeExtract(u32_t, p3, 2u);
    const Id num_invocations = ctx.OpCompositeExtract(u32_t, p3, 3u);

    const Id work_lbl = ctx.OpLabel();
    const Id exit_lbl = ctx.OpLabel();
    const Id in_bounds = ctx.OpULessThan(u1_t, prim_id, num_prims);
    ctx.OpSelectionMerge(exit_lbl, spv::SelectionControlMask::MaskNone);
    ctx.OpBranchConditional(in_bounds, work_lbl, exit_lbl);

    ctx.AddLabel(work_lbl);
    const Id out_prim_idx = ctx.OpIAdd(
        u32_t,
        ctx.OpIMul(u32_t, ctx.OpIAdd(u32_t, ctx.OpIMul(u32_t, inst_id, num_prims), prim_id),
                   num_invocations),
        invoc_id);
    ctx.OpStore(ctx.gs_out_prim_idx, out_prim_idx);
    ctx.OpStore(ctx.gs_out_tri_count, ctx.u32_zero_value);
    ctx.OpStore(ctx.gs_strip_len, ctx.u32_zero_value);
    ctx.OpStore(ctx.gs_prim_id, prim_id);
    ctx.OpStore(ctx.gs_invoc_id, invoc_id);

    const auto in_prim = ctx.runtime_info.hw.gs.in_primitive;
    const u32 num_verts_in = EmulatedGsInputVertCount(in_prim);
    const Id inst_vert_base = ctx.OpIMul(u32_t, inst_id, es_inst_stride);
    const Id is_odd_prim =
        ctx.OpINotEqual(u1_t, ctx.OpBitwiseAnd(u32_t, prim_id, ctx.u32_one_value),
                        ctx.u32_zero_value);
    Id restarted = ctx.false_value;

    for (u32 k = 0; k < num_verts_in; ++k) {
        Id idx_pos{};
        switch (in_prim) {
        case AmdGpu::PrimitiveType::PointList:
            idx_pos = prim_id;
            break;
        case AmdGpu::PrimitiveType::LineStrip:
            idx_pos = k == 0 ? prim_id : ctx.OpIAdd(u32_t, prim_id, ctx.ConstU32(k));
            break;
        case AmdGpu::PrimitiveType::TriangleStrip:
            if (k == 0) {
                idx_pos = prim_id;
            } else if (k == 1) {
                idx_pos = ctx.OpIAdd(
                    u32_t, prim_id,
                    ctx.OpSelect(u32_t, is_odd_prim, ctx.ConstU32(2u), ctx.ConstU32(1u)));
            } else {
                idx_pos = ctx.OpIAdd(
                    u32_t, prim_id,
                    ctx.OpSelect(u32_t, is_odd_prim, ctx.ConstU32(1u), ctx.ConstU32(2u)));
            }
            break;
        default: {
            const Id base = ctx.OpIMul(u32_t, prim_id, ctx.ConstU32(num_verts_in));
            idx_pos = k == 0 ? base : ctx.OpIAdd(u32_t, base, ctx.ConstU32(k));
            break;
        }
        }

        const Id idx_yes = ctx.OpLabel();
        const Id idx_u16 = ctx.OpLabel();
        const Id idx_u32 = ctx.OpLabel();
        const Id idx_merge_idx = ctx.OpLabel();
        const Id idx_no = ctx.OpLabel();
        const Id idx_merge = ctx.OpLabel();

        ctx.OpSelectionMerge(idx_merge, spv::SelectionControlMask::MaskNone);
        ctx.OpBranchConditional(is_indexed, idx_yes, idx_no);

        ctx.AddLabel(idx_yes);
        const Id elem = ctx.OpIAdd(u32_t, first_index, idx_pos);
        ctx.OpSelectionMerge(idx_merge_idx, spv::SelectionControlMask::MaskNone);
        ctx.OpBranchConditional(is_u16, idx_u16, idx_u32);

        ctx.AddLabel(idx_u16);
        const Id word_idx = ctx.OpShiftRightLogical(u32_t, elem, ctx.u32_one_value);
        const Id word_val = ctx.OpLoad(
            u32_t, ctx.OpAccessChain(ctx.esgs_index_buf_ptr, ctx.esgs_index_buf,
                                     ctx.u32_zero_value, word_idx));
        const Id bit_off = ctx.OpShiftLeftLogical(
            u32_t, ctx.OpBitwiseAnd(u32_t, elem, ctx.u32_one_value), ctx.ConstU32(4u));
        const Id val_u16 = ctx.OpBitFieldUExtract(u32_t, word_val, bit_off, ctx.ConstU32(16u));
        ctx.OpBranch(idx_merge_idx);

        ctx.AddLabel(idx_u32);
        const Id val_u32 = ctx.OpLoad(
            u32_t, ctx.OpAccessChain(ctx.esgs_index_buf_ptr, ctx.esgs_index_buf,
                                     ctx.u32_zero_value, elem));
        ctx.OpBranch(idx_merge_idx);

        ctx.AddLabel(idx_merge_idx);
        const Id val_indexed = ctx.OpPhi(u32_t, val_u16, idx_u16, val_u32, idx_u32);
        ctx.OpBranch(idx_merge);

        ctx.AddLabel(idx_no);
        ctx.OpBranch(idx_merge);

        ctx.AddLabel(idx_merge);
        const Id raw_idx = ctx.OpPhi(u32_t, val_indexed, idx_merge_idx, idx_pos, idx_no);

        const Id is_rst = ctx.OpLogicalAnd(
            u1_t, ctx.OpLogicalAnd(u1_t, is_indexed, prim_restart_en),
            ctx.OpIEqual(u1_t, raw_idx, prim_restart_idx));
        restarted = ctx.OpLogicalOr(u1_t, restarted, is_rst);

        const Id rel_idx = ctx.OpISub(u32_t, raw_idx, es_index_base);
        const Id es_slot =
            ctx.OpUMin(u32_t, ctx.OpIAdd(u32_t, inst_vert_base, rel_idx), es_max_verts);
        ctx.OpStore(ctx.OpAccessChain(ctx.private_u32, ctx.gs_es_slots, ctx.ConstU32(k)), es_slot);
    }

    const Id run_body_lbl = ctx.OpLabel();
    const Id after_body_lbl = ctx.OpLabel();
    ctx.OpSelectionMerge(after_body_lbl, spv::SelectionControlMask::MaskNone);
    ctx.OpBranchConditional(restarted, after_body_lbl, run_body_lbl);

    ctx.AddLabel(run_body_lbl);
    ctx.OpFunctionCall(ctx.void_id, gs_body_fn);
    ctx.OpBranch(after_body_lbl);

    ctx.AddLabel(after_body_lbl);
    ctx.OpFunctionCall(ctx.void_id, ctx.gs_epilogue_fn);
    ctx.OpBranch(exit_lbl);

    ctx.AddLabel(exit_lbl);
    ctx.OpReturn();
    ctx.OpFunctionEnd();
    return main;
}

Id DefineMain(EmitContext& ctx, const IR::Program& program) {
    if (ctx.IsEmulatedGs()) {
        return DefineEmulatedGsMain(ctx, program);
    }
    const Id void_function{ctx.TypeFunction(ctx.void_id)};
    const Id main{ctx.OpFunction(ctx.void_id, spv::FunctionControlMask::MaskNone, void_function)};
    for (IR::Block* const block : program.blocks) {
        block->SetDefinition(ctx.OpLabel());
    }
    Traverse(ctx, program);
    ctx.OpFunctionEnd();
    return main;
}

spv::ExecutionMode ExecutionMode(AmdGpu::TessellationType primitive) {
    switch (primitive) {
    case AmdGpu::TessellationType::Isoline:
        return spv::ExecutionMode::Isolines;
    case AmdGpu::TessellationType::Triangle:
        return spv::ExecutionMode::Triangles;
    case AmdGpu::TessellationType::Quad:
        return spv::ExecutionMode::Quads;
    }
    UNREACHABLE_MSG("Tessellation primitive {}", magic_enum::enum_name(primitive));
}

spv::ExecutionMode ExecutionMode(AmdGpu::TessellationPartitioning spacing) {
    switch (spacing) {
    case AmdGpu::TessellationPartitioning::Integer:
        return spv::ExecutionMode::SpacingEqual;
    case AmdGpu::TessellationPartitioning::FracOdd:
        return spv::ExecutionMode::SpacingFractionalOdd;
    case AmdGpu::TessellationPartitioning::FracEven:
        return spv::ExecutionMode::SpacingFractionalEven;
    case AmdGpu::TessellationPartitioning::Pow2:
        // Pow2 rounds tessellation factors to the nearest power of 2, which has no
        // direct Vulkan equivalent. SpacingEqual (integer) is the closest match.
        LOG_WARNING(Render_Vulkan, "Tessellation partitioning Pow2 has no Vulkan equivalent, "
                                   "falling back to SpacingEqual");
        return spv::ExecutionMode::SpacingEqual;
    default:
        break;
    }
    UNREACHABLE_MSG("Tessellation spacing {}", magic_enum::enum_name(spacing));
}

void SetupCapabilities(const Info& info, const Profile& profile, const RuntimeInfo& runtime_info,
                       EmitContext& ctx) {
    ctx.AddCapability(spv::Capability::Image1D);
    ctx.AddCapability(spv::Capability::Sampled1D);
    ctx.AddCapability(spv::Capability::ImageQuery);
    ctx.AddCapability(spv::Capability::Int8);
    ctx.AddCapability(spv::Capability::Int16);
    ctx.AddCapability(spv::Capability::Int64);
    ctx.AddCapability(spv::Capability::StorageBuffer8BitAccess);
    ctx.AddCapability(spv::Capability::StorageBuffer16BitAccess);
    if (info.uses_fp16) {
        ctx.AddCapability(spv::Capability::Float16);
    }
    if (info.uses_fp64) {
        ctx.AddCapability(spv::Capability::Float64);
    }
    if (info.has_storage_images) {
        ctx.AddCapability(spv::Capability::StorageImageExtendedFormats);
        ctx.AddCapability(spv::Capability::StorageImageReadWithoutFormat);
        ctx.AddCapability(spv::Capability::StorageImageWriteWithoutFormat);
        if (profile.supports_image_load_store_lod) {
            ctx.AddExtension("SPV_AMD_shader_image_load_store_lod");
            ctx.AddCapability(spv::Capability::ImageReadWriteLodAMD);
        }
    }
    if (info.has_image_gather) {
        ctx.AddCapability(spv::Capability::ImageGatherExtended);
    }
    if (info.has_image_query) {
        ctx.AddCapability(spv::Capability::ImageQuery);
    }
    if ((info.uses_image_atomic_float_min_max && profile.supports_image_fp32_atomic_min_max) ||
        (info.uses_buffer_atomic_float_min_max && profile.supports_buffer_fp32_atomic_min_max)) {
        ctx.AddExtension("SPV_EXT_shader_atomic_float_min_max");
        ctx.AddCapability(spv::Capability::AtomicFloat32MinMaxEXT);
    }
    if (info.uses_lane_id) {
        ctx.AddCapability(spv::Capability::GroupNonUniform);
    }
    if (info.uses_group_quad) {
        ctx.AddCapability(spv::Capability::GroupNonUniformQuad);
    }
    if (info.uses_group_shuffle) {
        ctx.AddCapability(spv::Capability::GroupNonUniformShuffle);
    }
    if (info.uses_group_ballot || info.loads.Get(IR::Attribute::SubgroupLtMask)) {
        ctx.AddCapability(spv::Capability::GroupNonUniformBallot);
    }
    if (info.uses_shader_clock) {
        if (ctx.profile.supports_shader_subgroup_clock) {
            ctx.AddExtension("SPV_KHR_shader_clock");
            ctx.AddCapability(spv::Capability::ShaderClockKHR);
        } else {
            LOG_WARNING(Render_Recompiler,
                        "Shader requires support for ShaderClockKHR capability"
                        " that your Vulkan instance does not advertise. Results may vary");
        }
    }
    const auto stage = info.sw_stage;
    if (stage == SwStage::Vertex) {
        ctx.AddExtension("SPV_KHR_shader_draw_parameters");
        ctx.AddCapability(spv::Capability::DrawParameters);
    }
    if (stage == SwStage::Geometry && !ctx.IsEmulatedGs()) {
        ctx.AddCapability(spv::Capability::Geometry);
    }
    if (info.hw_stage == HwStage::Fragment) {
        if (profile.supports_amd_shader_explicit_vertex_parameter) {
            ctx.AddExtension("SPV_AMD_shader_explicit_vertex_parameter");
        } else if (profile.supports_fragment_shader_barycentric) {
            ctx.AddExtension("SPV_KHR_fragment_shader_barycentric");
            ctx.AddCapability(spv::Capability::FragmentBarycentricKHR);
            ctx.AddCapability(spv::Capability::InterpolationFunction);
        }
        if (info.loads.Get(IR::Attribute::SampleIndex) ||
            runtime_info.hw.fs.addr_flags.linear_sample_ena ||
            runtime_info.hw.fs.addr_flags.persp_sample_ena ||
            (!profile.supports_amd_shader_explicit_vertex_parameter &&
             profile.supports_fragment_shader_barycentric &&
             info.loads.Get(IR::Attribute::BaryCoordSmoothSample))) {
            ctx.AddCapability(spv::Capability::SampleRateShading);
        }
        if (info.loads.GetAny(IR::Attribute::RenderTargetIndex)) {
            ctx.AddCapability(spv::Capability::Geometry);
        }
        if (info.stores.Get(IR::Attribute::StencilRef) && profile.supports_shader_stencil_export) {
            ctx.AddExtension("SPV_EXT_shader_stencil_export");
            ctx.AddCapability(spv::Capability::StencilExportEXT);
        }
    }
    if (stage == SwStage::TessellationControl || stage == SwStage::TessellationEval) {
        ctx.AddCapability(spv::Capability::Tessellation);
    }
    if (stage == SwStage::Vertex || stage == SwStage::TessellationControl ||
        stage == SwStage::TessellationEval) {
        if (info.stores.GetAny(IR::Attribute::RenderTargetIndex)) {
            ctx.AddCapability(spv::Capability::ShaderLayer);
        }
        if (info.stores.GetAny(IR::Attribute::ViewportIndex)) {
            ctx.AddCapability(spv::Capability::ShaderViewportIndex);
        }
    } else if (stage == SwStage::Geometry && !ctx.IsEmulatedGs() &&
               info.stores.GetAny(IR::Attribute::ViewportIndex)) {
        ctx.AddCapability(spv::Capability::MultiViewport);
    }
    if (info.uses_dma || ctx.VertexMotion()) {
        ctx.AddCapability(spv::Capability::PhysicalStorageBufferAddresses);
        ctx.AddExtension("SPV_KHR_physical_storage_buffer");
    }
    const auto shared_type_count = std::popcount(static_cast<u32>(info.shared_types));
    if (shared_type_count > 1 && profile.supports_workgroup_explicit_memory_layout) {
        ctx.AddExtension("SPV_KHR_workgroup_memory_explicit_layout");
        ctx.AddCapability(spv::Capability::WorkgroupMemoryExplicitLayoutKHR);
        ctx.AddCapability(spv::Capability::WorkgroupMemoryExplicitLayout16BitAccessKHR);
    }
    if (info.uses_buffer_int64_atomics || info.uses_shared_int64_atomics) {
        if (info.uses_buffer_int64_atomics) {
            ASSERT_MSG(ctx.profile.supports_buffer_int64_atomics,
                       "Shader requires support for atomic Int64 buffer operations that your "
                       "Vulkan instance does not advertise");
        }
        if (info.uses_shared_int64_atomics) {
            ASSERT_MSG(ctx.profile.supports_shared_int64_atomics,
                       "Shader requires support for atomic Int64 shared memory operations that "
                       "your Vulkan instance does not advertise");
        }
        ctx.AddCapability(spv::Capability::Int64Atomics);
    }
}

void DefineEntryPoint(const Info& info, EmitContext& ctx, Id main) {
    const std::span interfaces(ctx.interfaces.data(), ctx.interfaces.size());
    spv::ExecutionModel execution_model{};
    switch (info.sw_stage) {
    case SwStage::Compute: {
        const std::array<u32, 3> workgroup_size{ctx.runtime_info.hw.cs.workgroup_size};
        execution_model = spv::ExecutionModel::GLCompute;
        ctx.AddExecutionMode(main, spv::ExecutionMode::LocalSize, workgroup_size[0],
                             workgroup_size[1], workgroup_size[2]);
        break;
    }
    case SwStage::Vertex:
        execution_model = spv::ExecutionModel::Vertex;
        break;
    case SwStage::TessellationControl:
        execution_model = spv::ExecutionModel::TessellationControl;
        ctx.AddCapability(spv::Capability::Tessellation);
        ctx.AddExecutionMode(main, spv::ExecutionMode::OutputVertices,
                             ctx.runtime_info.sw.tcs.NumOutputControlPoints());
        break;
    case SwStage::TessellationEval: {
        execution_model = spv::ExecutionModel::TessellationEvaluation;
        ctx.AddExecutionMode(main, ExecutionMode(ctx.runtime_info.sw.tes.tess_type));
        ctx.AddExecutionMode(main, ExecutionMode(ctx.runtime_info.sw.tes.tess_partitioning));
        ctx.AddExecutionMode(main, ctx.runtime_info.sw.tes.tess_topology ==
                                           AmdGpu::TessellationTopology::TriangleCcw
                                       ? spv::ExecutionMode::VertexOrderCcw
                                       : spv::ExecutionMode::VertexOrderCw);
        break;
    }
    case SwStage::Fragment:
        execution_model = spv::ExecutionModel::Fragment;
        if (ctx.profile.lower_left_origin_mode) {
            ctx.AddExecutionMode(main, spv::ExecutionMode::OriginLowerLeft);
        } else {
            ctx.AddExecutionMode(main, spv::ExecutionMode::OriginUpperLeft);
        }
        if (info.has_discard) {
            ctx.AddCapability(spv::Capability::DemoteToHelperInvocation);
        }
        if (info.stores.GetAny(IR::Attribute::Depth)) {
            ctx.AddExecutionMode(main, spv::ExecutionMode::DepthReplacing);
        }
        break;
    case SwStage::Geometry:
        if (ctx.IsEmulatedGs()) {
            execution_model = spv::ExecutionModel::GLCompute;
            ctx.AddExecutionMode(main, spv::ExecutionMode::LocalSize, 64u, 1u, 1u);
            break;
        }
        execution_model = spv::ExecutionModel::Geometry;
        ctx.AddExecutionMode(main, GetInputPrimitiveType(ctx.runtime_info.hw.gs.in_primitive));
        ctx.AddExecutionMode(main, GetOutputPrimitiveType(ctx.runtime_info.hw.gs.out_primitive[0]));
        ctx.AddExecutionMode(main, spv::ExecutionMode::OutputVertices,
                             ctx.runtime_info.hw.gs.output_vertices);
        ctx.AddExecutionMode(main, spv::ExecutionMode::Invocations,
                             ctx.runtime_info.hw.gs.num_invocations);
        break;
    default:
        UNREACHABLE_MSG("Stage {}", u32(info.hw_stage));
    }
    ctx.AddEntryPoint(execution_model, main, "main", interfaces);
}

void SetupDenormFlushMode(EmitContext& ctx, const Profile& profile, const RuntimeInfo& runtime_info,
                          Id main_func) {
    const auto fp32_denorm_mode = runtime_info.props.fp_denorm_mode32;
    if (fp32_denorm_mode == AmdGpu::FpDenormMode::InOutFlush) {
        if (profile.support_fp32_denorm_flush) {
            ctx.AddCapability(spv::Capability::DenormFlushToZero);
            ctx.AddExecutionMode(main_func, spv::ExecutionMode::DenormFlushToZero, 32U);
        } else {
            static std::once_flag logged;
            std::call_once(logged, [] {
                LOG_WARNING(Render_Vulkan, "Float32 denorm flushing is not supported by the GPU");
            });
        }
    } else {
        LOG_WARNING(Render_Vulkan, "Unknown FP denorm mode {}", u32(fp32_denorm_mode));
    }

    if (!ctx.info.uses_fp16 && !ctx.info.uses_fp64) {
        return;
    }

    const auto fp16_64_denorm_mode = runtime_info.props.fp_denorm_mode16_64;
    const auto same_denorm_mode = fp16_64_denorm_mode == fp32_denorm_mode;
    if (!same_denorm_mode && !profile.supports_denorm_behavior_independence) {
        static std::once_flag logged;
        std::call_once(logged, [] {
            LOG_WARNING(Render_Vulkan, "Float32 and Float16/64 denorm modes are different but the "
                                       "GPU does not support that");
        });
        return;
    }

    if (fp16_64_denorm_mode == AmdGpu::FpDenormMode::InOutFlush) {
        if (profile.support_fp16_denorm_flush) {
            ctx.AddCapability(spv::Capability::DenormFlushToZero);
            ctx.AddExecutionMode(main_func, spv::ExecutionMode::DenormFlushToZero, 16U);
        } else {
            static std::once_flag logged;
            std::call_once(logged, [] {
                LOG_WARNING(Render_Vulkan, "Float16 denorm flushing is not supported by the GPU");
            });
        }
        if (profile.support_fp64_denorm_flush) {
            ctx.AddCapability(spv::Capability::DenormFlushToZero);
            ctx.AddExecutionMode(main_func, spv::ExecutionMode::DenormFlushToZero, 64U);
        } else {
            static std::once_flag logged;
            std::call_once(logged, [] {
                LOG_WARNING(Render_Vulkan, "Float64 denorm flushing is not supported by the GPU");
            });
        }
    } else if (fp16_64_denorm_mode == AmdGpu::FpDenormMode::InOutAllow) {
        if (profile.support_fp16_denorm_preserve) {
            ctx.AddCapability(spv::Capability::DenormPreserve);
            ctx.AddExecutionMode(main_func, spv::ExecutionMode::DenormPreserve, 16U);
        } else {
            static std::once_flag logged;
            std::call_once(logged, [] {
                LOG_WARNING(Render_Vulkan, "Float16 denorm preserving is not supported by the GPU");
            });
        }
        if (profile.support_fp64_denorm_preserve) {
            ctx.AddCapability(spv::Capability::DenormPreserve);
            ctx.AddExecutionMode(main_func, spv::ExecutionMode::DenormPreserve, 64U);
        } else {
            static std::once_flag logged;
            std::call_once(logged, [] {
                LOG_WARNING(Render_Vulkan, "Float64 denorm preserving is not supported by the GPU");
            });
        }
    } else {
        LOG_WARNING(Render_Vulkan, "Unknown Float16/64 denorm mode {}", u32(fp16_64_denorm_mode));
    }
}

void SetupRoundingMode(EmitContext& ctx, const Profile& profile, const RuntimeInfo& runtime_info,
                       Id main_func) {
    const auto fp_round_mode = runtime_info.props.fp_round_mode32;
    if (fp_round_mode == AmdGpu::FpRoundMode::ToZero) {
        if (profile.support_fp32_round_to_zero) {
            ctx.AddCapability(spv::Capability::RoundingModeRTZ);
            ctx.AddExecutionMode(main_func, spv::ExecutionMode::RoundingModeRTZ, 32U);
        } else {
            static std::once_flag logged;
            std::call_once(logged, [] {
                LOG_WARNING(Render_Vulkan, "Float32 rounding to zero is not supported by the GPU");
            });
        }
    } else if (fp_round_mode != AmdGpu::FpRoundMode::NearestEven) {
        LOG_WARNING(Render_Vulkan, "Unimplemented FP rounding mode {}",
                    magic_enum::enum_name(fp_round_mode));
    }

    if (ctx.info.uses_fp16 || ctx.info.uses_fp64) {
        const auto fp16_64_round_mode = runtime_info.props.fp_round_mode16_64;
        const auto same_round_mode = fp16_64_round_mode == fp_round_mode;
        if (!same_round_mode && !profile.supports_rounding_mode_independence) {
            static std::once_flag logged;
            std::call_once(logged, [] {
                LOG_WARNING(Render_Vulkan, "Float32 and Float16/64 rounding modes are different "
                                           "but the GPU does not support that");
            });
            return;
        }

        if (fp16_64_round_mode == AmdGpu::FpRoundMode::ToZero) {
            if (ctx.info.uses_fp16) {
                if (profile.support_fp16_round_to_zero) {
                    ctx.AddCapability(spv::Capability::RoundingModeRTZ);
                    ctx.AddExecutionMode(main_func, spv::ExecutionMode::RoundingModeRTZ, 16U);
                } else {
                    static std::once_flag logged;
                    std::call_once(logged, [] {
                        LOG_WARNING(Render_Vulkan,
                                    "Float16 rounding to zero is not supported by the GPU");
                    });
                }
            }
            if (ctx.info.uses_fp64) {
                if (profile.support_fp64_round_to_zero) {
                    ctx.AddCapability(spv::Capability::RoundingModeRTZ);
                    ctx.AddExecutionMode(main_func, spv::ExecutionMode::RoundingModeRTZ, 64U);
                } else {
                    static std::once_flag logged;
                    std::call_once(logged, [] {
                        LOG_WARNING(Render_Vulkan,
                                    "Float64 rounding to zero is not supported by the GPU");
                    });
                }
            }
        } else if (fp16_64_round_mode != AmdGpu::FpRoundMode::NearestEven) {
            LOG_WARNING(Render_Vulkan, "Unknown Float16/64 rounding mode {}",
                        u32(fp16_64_round_mode));
        }
    }
}

void SetupInfNanPreserveMode(EmitContext& ctx, const Profile& profile,
                             const RuntimeInfo& runtime_info, Id main_func) {
    if (profile.support_fp16_signed_zero_inf_nan_preserve ||
        profile.support_fp32_signed_zero_inf_nan_preserve ||
        profile.support_fp64_signed_zero_inf_nan_preserve) {
        ctx.AddCapability(spv::Capability::SignedZeroInfNanPreserve);
    }

    if (profile.support_fp32_signed_zero_inf_nan_preserve) {
        ctx.AddExecutionMode(main_func, spv::ExecutionMode::SignedZeroInfNanPreserve, 32U);
    } else {
        static std::once_flag logged;
        std::call_once(logged, [] {
            LOG_WARNING(Render_Vulkan,
                        "Float32 signed zero/inf/nan preserve mode is not supported by the GPU");
        });
    }
    if (ctx.info.uses_fp16) {
        if (profile.support_fp16_signed_zero_inf_nan_preserve) {
            ctx.AddExecutionMode(main_func, spv::ExecutionMode::SignedZeroInfNanPreserve, 16U);
        } else {
            static std::once_flag logged;
            std::call_once(logged, [] {
                LOG_WARNING(
                    Render_Vulkan,
                    "Float16 signed zero/inf/nan preserve mode is not supported by the GPU");
            });
        }
    }
    if (ctx.info.uses_fp64) {
        if (profile.support_fp64_signed_zero_inf_nan_preserve) {
            ctx.AddExecutionMode(main_func, spv::ExecutionMode::SignedZeroInfNanPreserve, 64U);
        } else {
            static std::once_flag logged;
            std::call_once(logged, [] {
                LOG_WARNING(
                    Render_Vulkan,
                    "Float64 signed zero/inf/nan preserve mode is not supported by the GPU");
            });
        }
    }
}

void SetupFloatMode(EmitContext& ctx, const Profile& profile, const RuntimeInfo& runtime_info,
                    Id main_func) {
    ctx.AddExtension("SPV_KHR_float_controls");
    SetupDenormFlushMode(ctx, profile, runtime_info, main_func);
    SetupRoundingMode(ctx, profile, runtime_info, main_func);
    SetupInfNanPreserveMode(ctx, profile, runtime_info, main_func);
}

void PatchPhiNodes(const IR::Program& program, EmitContext& ctx) {
    auto inst{program.blocks.front()->begin()};
    size_t block_index{0};
    ctx.PatchDeferredPhi([&](u32 phi_arg, Id first_parent) {
        if (phi_arg == 0) {
            ++inst;
            while (inst == program.blocks[block_index]->end() ||
                   inst->GetOpcode() != IR::Opcode::Phi) {
                ++block_index;
                inst = program.blocks[block_index]->begin();
            }
        }
        ASSERT(inst != program.blocks[block_index]->end());
        const Id arg = ctx.Def(inst->Arg(phi_arg));
        const Id parent = ctx.first_to_last_label_map[first_parent.value];
        return std::make_pair(arg, parent);
    });
}
} // Anonymous namespace

std::vector<u32> EmitSPIRV(const Profile& profile, const RuntimeInfo& runtime_info,
                           const IR::Program& program, Bindings& binding) {
    EmitContext ctx{profile, runtime_info, program.info, binding};
    if (ctx.IsEmulatedGs()) {
        program.info.gs_max_out_tris = ComputeEmulatedGsMaxOutPrims(runtime_info, program);
    }
    const Id main{DefineMain(ctx, program)};
    DefineEntryPoint(program.info, ctx, main);
    SetupCapabilities(program.info, profile, runtime_info, ctx);
    SetupFloatMode(ctx, profile, runtime_info, main);
    PatchPhiNodes(program, ctx);
    binding.user_data += program.info.ud_mask.NumRegs();
    return ctx.Assemble();
}

std::vector<u32> EmitEmulatedGsPassthroughVS(u32 spirv_version, u32 num_attrs) {
    Sirit::Module mod{spirv_version};
    mod.SetMemoryModel(spv::AddressingModel::Logical, spv::MemoryModel::GLSL450);
    mod.AddCapability(spv::Capability::Shader);

    const Id void_t = mod.TypeVoid();
    const Id u32_t = mod.TypeUInt(32);
    const Id f32_t = mod.TypeFloat(32);
    const Id f32x4_t = mod.TypeVector(f32_t, 4);
    const Id u32_zero = mod.Constant(u32_t, 0u);

    const Id arr_t = mod.TypeRuntimeArray(f32_t);
    mod.Decorate(arr_t, spv::Decoration::ArrayStride, 4u);
    const Id ssbo_struct = mod.TypeStruct(arr_t);
    mod.Decorate(ssbo_struct, spv::Decoration::Block);
    mod.MemberDecorate(ssbo_struct, 0u, spv::Decoration::Offset, 0u);
    const Id ssbo_ptr_t = mod.TypePointer(spv::StorageClass::StorageBuffer, ssbo_struct);
    const Id ssbo_f32_ptr = mod.TypePointer(spv::StorageClass::StorageBuffer, f32_t);
    const Id gs_out = mod.AddGlobalVariable(ssbo_ptr_t, spv::StorageClass::StorageBuffer);
    mod.Decorate(gs_out, spv::Decoration::DescriptorSet, 1u);
    mod.Decorate(gs_out, spv::Decoration::Binding, 1u);
    mod.Decorate(gs_out, spv::Decoration::NonWritable);
    mod.Name(gs_out, "esgs_gs_out");

    const Id in_u32_ptr = mod.TypePointer(spv::StorageClass::Input, u32_t);
    const Id out_f32x4_ptr = mod.TypePointer(spv::StorageClass::Output, f32x4_t);

    const Id vertex_index = mod.AddGlobalVariable(in_u32_ptr, spv::StorageClass::Input);
    mod.Decorate(vertex_index, spv::Decoration::BuiltIn, spv::BuiltIn::VertexIndex);

    const Id out_pos = mod.AddGlobalVariable(out_f32x4_ptr, spv::StorageClass::Output);
    mod.Decorate(out_pos, spv::Decoration::BuiltIn, spv::BuiltIn::Position);

    std::vector<Id> interfaces;
    interfaces.push_back(gs_out);
    interfaces.push_back(vertex_index);
    interfaces.push_back(out_pos);

    std::vector<Id> out_attrs;
    out_attrs.reserve(num_attrs);
    for (u32 a = 0; a < num_attrs; ++a) {
        const Id attr = mod.AddGlobalVariable(out_f32x4_ptr, spv::StorageClass::Output);
        mod.Decorate(attr, spv::Decoration::Location, a);
        out_attrs.push_back(attr);
        interfaces.push_back(attr);
    }

    const Id main_fn_t = mod.TypeFunction(void_t);
    const Id main_fn = mod.OpFunction(void_t, spv::FunctionControlMask::MaskNone, main_fn_t);
    mod.Name(main_fn, "main");
    mod.AddLabel();

    const u32 stride_floats = (1u + num_attrs) * 4u;
    const Id vid = mod.OpLoad(u32_t, vertex_index);
    const Id base = mod.OpIMul(u32_t, vid, mod.Constant(u32_t, stride_floats));

    const auto load_vec4 = [&](u32 slot) {
        std::array<Id, 4> c{};
        for (u32 i = 0; i < 4; ++i) {
            const u32 off = slot * 4u + i;
            const Id idx = off == 0 ? base : mod.OpIAdd(u32_t, base, mod.Constant(u32_t, off));
            c[i] = mod.OpLoad(f32_t, mod.OpAccessChain(ssbo_f32_ptr, gs_out, u32_zero, idx));
        }
        return mod.OpCompositeConstruct(f32x4_t, c);
    };

    mod.OpStore(out_pos, load_vec4(0u));
    for (u32 a = 0; a < num_attrs; ++a) {
        mod.OpStore(out_attrs[a], load_vec4(1u + a));
    }
    mod.OpReturn();
    mod.OpFunctionEnd();

    mod.AddEntryPoint(spv::ExecutionModel::Vertex, main_fn, "main", interfaces);
    return mod.Assemble();
}

Id EmitPhi(EmitContext& ctx, IR::Inst* inst) {
    const size_t num_args{inst->NumArgs()};
    boost::container::small_vector<Id, 32> blocks;
    blocks.reserve(num_args);
    for (size_t index = 0; index < num_args; ++index) {
        blocks.push_back(inst->PhiBlock(index)->Definition<Id>());
    }
    // The type of a phi instruction is stored in its flags
    const Id result_type{TypeId(ctx, inst->Flags<IR::Type>())};
    return ctx.DeferredOpPhi(result_type, std::span(blocks.data(), blocks.size()));
}

void EmitVoid(EmitContext&) {}

Id EmitConditionRef(EmitContext& ctx, const IR::Value& value) {
    const Id id{ctx.Def(value)};
    ASSERT_MSG(Sirit::ValidId(id), "Forward identity declaration");
    return id;
}

Id EmitGetPcLo(EmitContext& ctx, const IR::Value& value) {
    const Id id{ctx.Def(value)};
    ASSERT_MSG(Sirit::ValidId(id), "Forward identity declaration");
    return id;
}

void EmitGetScc(EmitContext& ctx) {
    UNREACHABLE_MSG("Unreachable instruction");
}

void EmitGetExec(EmitContext& ctx) {
    UNREACHABLE_MSG("Unreachable instruction");
}

void EmitGetVcc(EmitContext& ctx) {
    UNREACHABLE_MSG("Unreachable instruction");
}

void EmitGetVccLo(EmitContext& ctx) {
    UNREACHABLE_MSG("Unreachable instruction");
}

void EmitGetVccHi(EmitContext& ctx) {
    UNREACHABLE_MSG("Unreachable instruction");
}

void EmitGetM0(EmitContext& ctx) {
    UNREACHABLE_MSG("Unreachable instruction");
}

void EmitSetScc(EmitContext& ctx) {
    UNREACHABLE_MSG("Unreachable instruction");
}

void EmitSetExec(EmitContext& ctx) {
    UNREACHABLE_MSG("Unreachable instruction");
}

void EmitSetVcc(EmitContext& ctx) {
    UNREACHABLE_MSG("Unreachable instruction");
}

void EmitSetVccLo(EmitContext& ctx) {
    UNREACHABLE_MSG("Unreachable instruction");
}

void EmitSetVccHi(EmitContext& ctx) {
    UNREACHABLE_MSG("Unreachable instruction");
}

void EmitSetM0(EmitContext& ctx) {
    UNREACHABLE_MSG("Unreachable instruction");
}

} // namespace Shader::Backend::SPIRV
