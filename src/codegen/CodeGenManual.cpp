#include "codegen/CodeGen.h"

#include "ast/Analysis.h"
#include "common/Error.h"

#include <optional>

namespace pgt
{

    namespace
    {

        enum class MemPath
        {
            Live,
            Freed,
            Dead
        };

        class MemPathCheck
        {
        public:
            explicit MemPathCheck(const MemBlock &region) : region_(region)
            {
            }

            void run()
            {
                if (walk(region_.body, MemPath::Live) == MemPath::Live)
                    fail("'" + region_.name + "' is never freed: add 'var& std::memory::memfree != " + region_.name +
                             " := (...)' to the memalloc block",
                         region_);
            }

        private:
            struct Breakable
            {
                bool loop;
                std::vector<MemPath> exits;
            };

            [[noreturn]] void fail(const std::string &msg, const Stmt &at) const
            {
                throw CompileError(msg, at.line, at.col);
            }

            MemPath merge(MemPath a, MemPath b, const Stmt &at) const
            {
                if (a == MemPath::Dead)
                    return b;
                if (b == MemPath::Dead || a == b)
                    return a;
                fail("'" + region_.name + "' is freed on one path and still allocated on another", at);
            }

            bool insideLoop() const
            {
                for (const Breakable &b : breakables_)
                    if (b.loop)
                        return true;
                return false;
            }

            MemPath leave(MemPath st, const char *what, const Stmt &at) const
            {
                if (st == MemPath::Live)
                    fail(std::string("'") + what + "' leaves the memalloc block while '" + region_.name +
                             "' is not freed",
                         at);
                return MemPath::Dead;
            }

            MemPath walk(const Block &block, MemPath st)
            {
                for (const StmtPtr &s : block)
                    st = step(*s, st);
                return st;
            }

            MemPath loopBody(const Block &body, MemPath st)
            {
                breakables_.push_back({true, {}});
                walk(body, st);
                breakables_.pop_back();
                return st;
            }

            MemPath step(const Stmt &s, MemPath st)
            {
                if (auto *m = dynamic_cast<const MemBlock *>(&s))
                {
                    if (!m->release)
                    {
                        if (m->name == region_.name)
                            fail("'" + m->name + "' is already in a memalloc block", s);
                        return walk(m->body, st);
                    }
                    if (m->name != region_.name)
                        return merge(st, walk(m->failBody, st), s);
                    if (st == MemPath::Freed)
                        fail("'" + m->name + "' is already freed", s);
                    if (insideLoop())
                        fail("memfree of '" + m->name + "' cannot be inside a loop: it would run more than once", s);
                    walk(m->failBody, MemPath::Freed);
                    return st == MemPath::Dead ? st : MemPath::Freed;
                }
                if (dynamic_cast<const Defer *>(&s))
                    fail("'defer' cannot be used inside a memalloc block: it would run after the memory is freed", s);
                if (dynamic_cast<const Return *>(&s))
                    return leave(st, "return", s);
                if (callsExit(&s))
                    return MemPath::Dead;
                if (dynamic_cast<const Break *>(&s))
                {
                    if (breakables_.empty())
                        return leave(st, "break", s);
                    breakables_.back().exits.push_back(st);
                    return MemPath::Dead;
                }
                if (dynamic_cast<const Continue *>(&s))
                    return insideLoop() ? MemPath::Dead : leave(st, "continue", s);
                if (auto *i = dynamic_cast<const If *>(&s))
                {
                    auto *state = dynamic_cast<const MemState *>(i->cond.get());
                    bool own = state && state->name == region_.name;
                    MemPath a = walk(i->thenBody, st);
                    MemPath b = walk(i->elseBody, own ? MemPath::Dead : st);
                    return merge(a, b, s);
                }
                if (auto *l = dynamic_cast<const Loop *>(&s))
                    return loopBody(l->body, st);
                if (auto *l = dynamic_cast<const ForIn *>(&s))
                    return loopBody(l->body, st);
                if (auto *sw = dynamic_cast<const Switch *>(&s))
                {
                    breakables_.push_back({false, {}});
                    MemPath out = sw->hasDefault ? walk(sw->defaultBody, st) : st;
                    for (const Case &c : sw->cases)
                        out = merge(out, walk(c.body, st), s);
                    for (MemPath p : breakables_.back().exits)
                        out = merge(out, p, s);
                    breakables_.pop_back();
                    return out;
                }
                return st;
            }

            const MemBlock &region_;
            std::vector<Breakable> breakables_;
        };

    }

    void CodeGen::markAssigned(const Expr &target)
    {
        const Expr *e = &target;
        for (;;)
        {
            if (auto *idx = dynamic_cast<const Index *>(e))
                e = idx->base.get();
            else if (auto *sel = dynamic_cast<const Selector *>(e))
                e = sel->base.get();
            else
                break;
        }
        if (auto *ref = dynamic_cast<const VarRef *>(e))
            markAssigned(ref->name);
    }

    void CodeGen::markAssigned(const std::string &name)
    {
        if (Var *v = lookupLocal(name))
            v->unset = false;
    }

    CodeGen::MemSize CodeGen::genMemSize(const MemBlock &stmt)
    {
        MemSize out;
        out.elem = resolveType(stmt.elem);
        if (isManaged(out.elem))
            fail("a memory block is measured in plain types, not " + out.elem->name() + "; write ([byte] N)",
                 stmt.elem.line, stmt.elem.col);
        out.fixed = constValue(*stmt.count);
        if (out.fixed && *out.fixed < 0)
            fail("the size of a memory block cannot be negative", stmt.count->line, stmt.count->col);
        Value n = genExpr(*stmt.count, types_.intT);
        if (!n.type->isIntegral())
            fail("the size of a memory block must be an integer, found " + n.type->name(), stmt.count->line,
                 stmt.count->col);
        out.count = builder_.CreateIntCast(n.value, builder_.getInt64Ty(), !n.type->isUnsigned());
        flushTemps();
        return out;
    }

    llvm::Value *CodeGen::memName(const std::string &name)
    {
        StringLit lit;
        lit.value = name;
        return genExpr(lit).value;
    }

    void CodeGen::genMemAlloc(const MemBlock &stmt)
    {
        requireImport("memory", "memory", stmt.line, stmt.col);
        Var *found = lookupLocal(stmt.name);
        if (!found)
            fail(pkg_->globals.count(stmt.name)
                     ? "'" + stmt.name + "' is global; memalloc works only with local variables"
                     : "memalloc needs an existing variable, but '" + stmt.name + "' is not declared",
                 stmt.line, stmt.col);
        if (found->blockSlot)
            fail("'" + stmt.name + "' is already in a memalloc block", stmt.line, stmt.col);
        if (found->isConst)
            fail("'" + stmt.name + "' is a constant and cannot be moved by memalloc", stmt.line, stmt.col);
        if (found->unset)
            fail("'" + stmt.name + "' is empty: give it a value before memalloc", stmt.line, stmt.col);
        if (heapVars_.count(stmt.name))
            fail("memalloc cannot move '" + stmt.name + "': its address is taken with '&'", stmt.line, stmt.col);
        MemPathCheck(stmt).run();

        Var outer = *found;
        MemSize size = genMemSize(stmt);
        const llvm::DataLayout &dl = module_->getDataLayout();
        Wide need = static_cast<Wide>(dl.getTypeAllocSize(llvmType(outer.type)).getFixedValue());
        Wide unit = static_cast<Wide>(dl.getTypeAllocSize(llvmType(size.elem)).getFixedValue());
        if (size.fixed && *size.fixed * unit < need)
            fail("the block is too small for '" + stmt.name + "': " + outer.type->name() + " needs " +
                     std::to_string(static_cast<long long>(need)) + " bytes",
                 stmt.count->line, stmt.count->col);

        llvm::Value *name = memName(stmt.name);
        auto *ptr = builder_.getPtrTy();
        llvm::Value *data = builder_.CreateCall(
            memoryFn("memalloc").fn, {outer.addr, typeDesc(outer.type), size.count, sizeOf(size.elem), name});

        Var inner;
        inner.type = outer.type;
        inner.indirect = true;
        inner.addr = entryAlloca(ptr, stmt.name + ".where");
        inner.blockSlot = entryAlloca(ptr, stmt.name + ".block");
        inner.home = outer.addr;
        inner.memSize = size;
        builder_.CreateStore(data, inner.addr);
        builder_.CreateStore(data, inner.blockSlot);

        pushScope();
        scopes_.back().vars[stmt.name] = inner;
        genBlock(stmt.body);
        popScope();
        builder_.CreateCall(memoryFn("memend").fn, {builder_.CreateLoad(ptr, inner.blockSlot), name});
    }

    void CodeGen::genMemFree(const MemBlock &stmt)
    {
        requireImport("memory", "memory", stmt.line, stmt.col);
        Var *found = lookupLocal(stmt.name);
        if (!found || !found->blockSlot)
            fail("memfree of '" + stmt.name + "' must be inside its own memalloc block", stmt.line, stmt.col);
        Var var = *found;
        MemSize size = genMemSize(stmt);
        if (size.elem != var.memSize.elem)
            fail("'" + stmt.name + "' was allocated as [" + var.memSize.elem->name() + "], but is freed as [" +
                     size.elem->name() + "]",
                 stmt.elem.line, stmt.elem.col);
        if (size.fixed && var.memSize.fixed && *size.fixed != *var.memSize.fixed)
            fail("'" + stmt.name + "' was allocated with size " +
                     std::to_string(static_cast<long long>(*var.memSize.fixed)) + ", but is freed with size " +
                     std::to_string(static_cast<long long>(*size.fixed)),
                 stmt.count->line, stmt.count->col);
        checkMemState(*stmt.onFail, var);

        auto *ptr = builder_.getPtrTy();
        llvm::Value *left = builder_.CreateCall(
            memoryFn("memfree").fn, {builder_.CreateLoad(ptr, var.blockSlot), var.home, typeDesc(var.type), size.count,
                                     sizeOf(size.elem), memName(stmt.name)});
        builder_.CreateStore(llvm::ConstantPointerNull::get(ptr), var.blockSlot);
        builder_.CreateStore(var.home, var.addr);

        llvm::Value *zero = builder_.getInt64(0);
        llvm::Value *bad = stmt.onFail->orNull ? builder_.CreateICmpNE(left, zero) : builder_.CreateICmpSGT(left, zero);
        llvm::Function *f = builder_.GetInsertBlock()->getParent();
        auto *failBB = llvm::BasicBlock::Create(ctx_, "memfree.fail", f);
        auto *doneBB = llvm::BasicBlock::Create(ctx_, "memfree.done", f);
        builder_.CreateCondBr(bad, failBB, doneBB);
        builder_.SetInsertPoint(failBB);
        genBlock(stmt.failBody);
        builder_.CreateBr(doneBB);
        builder_.SetInsertPoint(doneBB);
    }

    void CodeGen::checkMemState(const MemState &state, const Var &var)
    {
        if (resolveType(state.elem) != var.memSize.elem)
            fail("'" + state.name + "' was allocated as [" + var.memSize.elem->name() + "]; write free[" +
                     var.memSize.elem->name() + "]",
                 state.line, state.col);
    }

    CodeGen::Value CodeGen::genMemState(const MemState &state)
    {
        Var *var = lookupLocal(state.name);
        if (!var || !var->blockSlot)
            fail("'" + state.name + "' is not in a memalloc block", state.line, state.col);
        checkMemState(state, *var);
        llvm::Value *block = builder_.CreateLoad(builder_.getPtrTy(), var->blockSlot);
        return Value{builder_.CreateCall(memoryFn("memready").fn, {block, memName(state.name)}), types_.boolT};
    }

}
