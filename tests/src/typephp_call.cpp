#include "phpx_test.h"
#include "typephp_helper.h"

using namespace php;

TEST(typephp_call, function_cache_supports_monomorphic_and_polymorphic_strings) {
    eval(R"PHP(
        function phpx_cached_first(int $value): int { return $value + 1; }
        function phpx_cached_second(int $value): int { return $value + 2; }
        function phpx_cached_many(int $a, int $b, int $c, int $d, int $e): int {
            return $a + $b + $c + $d + $e;
        }
    )PHP");

    FunctionCallCacheSlot cache;
    std::array<Variant, 1> one_arg{1};
    EXPECT_EQ(typephp_call_cached("phpx_cached_first", cache, one_arg).toInt(), 2);
    one_arg[0] = 2;
    EXPECT_EQ(typephp_call_cached("phpx_cached_first", cache, one_arg).toInt(), 3);
    one_arg[0] = 3;
    EXPECT_EQ(typephp_call_cached("phpx_cached_second", cache, one_arg).toInt(), 5);
    one_arg[0] = 4;
    EXPECT_EQ(typephp_call_cached("phpx_cached_first", cache, one_arg).toInt(), 5);

    std::array<Variant, 5> five_args{1, 2, 3, 4, 5};
    EXPECT_EQ(typephp_call_cached("phpx_cached_many", cache, five_args).toInt(), 15);
}

TEST(typephp_call, var_list_deduces_fixed_argument_storage) {
    static_assert(std::is_same_v<decltype(VarList{"phpx_cached_first", 1}), VarList<2>>);

    int evaluation_order = 0;
    auto advance = [&evaluation_order]() {
        return ++evaluation_order;
    };
    VarList ordered{evaluation_order, advance(), evaluation_order};
    EXPECT_EQ(ordered.values_[0].toInt(), 0);
    EXPECT_EQ(ordered.values_[1].toInt(), 1);
    EXPECT_EQ(ordered.values_[2].toInt(), 1);

    eval(R"PHP(
        function phpx_var_list_target(int $value): int { return $value + 1; }
        function phpx_var_list_increment(int &$value): int { return ++$value; }
        function phpx_var_list_no_args(): int { return 42; }
    )PHP");
    FunctionCallCacheSlot cache;
    EXPECT_EQ(typephp_call_cached("phpx_var_list_target", cache, VarList{4}).toInt(), 5);

    Variant value = 10;
    Reference reference = value.toReference();
    EXPECT_EQ(typephp_call_cached("phpx_var_list_increment", cache, VarList{&reference}).toInt(), 11);
    EXPECT_EQ(value.toInt(), 11);

    EXPECT_EQ(typephp_call_cached("phpx_var_list_no_args", cache, VarList{}).toInt(), 42);
}

TEST(typephp_call, fixed_argument_path_preserves_references_and_exceptions) {
    eval(R"PHP(
        function phpx_cached_increment(int &$value): int { return ++$value; }
        function phpx_cached_throw(): never { throw new RuntimeException('cached failure'); }
    )PHP");

    FunctionCallCacheSlot cache;
    Variant value = 10;
    Reference reference = value.toReference();
    std::array<Variant, 1> args{&reference};
    EXPECT_EQ(typephp_call_cached("phpx_cached_increment", cache, args).toInt(), 11);
    EXPECT_EQ(value.toInt(), 11);

    try {
        typephp_call_cached("phpx_cached_throw", cache);
        FAIL() << "expected php::Exception";
    } catch (zend_object *) {
        Object exception = catchException();
        EXPECT_STREQ(exception.call("getMessage").toCString(), "cached failure");
    }
}

TEST(typephp_call, non_string_callables_are_not_retained) {
    Variant closure = eval("return static fn (int $value): int => $value + 3;");
    Variant alternate = eval("return static fn (int $value): int => $value + 5;");
    FunctionCallCacheSlot cache;
    const uint32_t references = GC_REFCOUNT(closure.object());
    const uint32_t alternate_references = GC_REFCOUNT(alternate.object());

    EXPECT_EQ(typephp_call_cached(closure, cache, VarList{4}).toInt(), 7);
    EXPECT_EQ(typephp_call_cached(alternate, cache, VarList{4}).toInt(), 9);
    EXPECT_EQ(typephp_call_cached(closure, cache, VarList{5}).toInt(), 8);
    EXPECT_EQ(GC_REFCOUNT(closure.object()), references);
    EXPECT_EQ(GC_REFCOUNT(alternate.object()), alternate_references);
    closure.unset();
    alternate.unset();
    EXPECT_TRUE(closure.isUndef());
    EXPECT_TRUE(alternate.isUndef());
}

TEST(typephp_call, resolves_array_and_invokable_object_callables_without_retaining_them) {
    eval(R"PHP(
        class PhpxCachedArrayCallable {
            public function run(int $value): int { return $value + 7; }
        }
        class PhpxCachedInvokable {
            public function __invoke(int $value): int { return $value + 9; }
        }
    )PHP");

    Variant object = eval("return new PhpxCachedArrayCallable();");
    Array array_callable{object, "run"};
    Variant invokable = eval("return new PhpxCachedInvokable();");
    FunctionCallCacheSlot cache;

    EXPECT_EQ(typephp_call_cached(array_callable, cache, VarList{1}).toInt(), 8);
    EXPECT_EQ(typephp_call_cached(invokable, cache, VarList{1}).toInt(), 10);
    EXPECT_EQ(typephp_call_cached(array_callable, cache, VarList{2}).toInt(), 9);
}

TEST(typephp_call, invokable_instances_keep_their_own_binding_and_scope) {
    eval(R"PHP(
        class PhpxBoundInvokable {
            public function __construct(private int $n) {}
            public function __invoke(int $x): string { return static::class . ':' . ($this->n + $x); }
        }
        class PhpxBoundInvokableChild extends PhpxBoundInvokable {}
    )PHP");
    FunctionCallCacheSlot cache;
    Variant a = eval("return new PhpxBoundInvokable(10);");
    Variant b = eval("return new PhpxBoundInvokable(20);");
    Variant child = eval("return new PhpxBoundInvokableChild(30);");
    const uint32_t references = GC_REFCOUNT(a.object());
    EXPECT_EQ(typephp_call_cached(a, cache, VarList{1}).toString(), "PhpxBoundInvokable:11");
    EXPECT_EQ(typephp_call_cached(b, cache, VarList{2}).toString(), "PhpxBoundInvokable:22");
    EXPECT_EQ(typephp_call_cached(child, cache, VarList{3}).toString(), "PhpxBoundInvokableChild:33");
    EXPECT_EQ(typephp_call_cached("strlen", cache, VarList{"abc"}).toInt(), 3);
    EXPECT_EQ(typephp_call_cached(a, cache, VarList{4}).toString(), "PhpxBoundInvokable:14");
    EXPECT_EQ(typephp_call_cached("strlen", cache, VarList{"abcd"}).toInt(), 4);
    EXPECT_EQ(GC_REFCOUNT(a.object()), references);
}

TEST(typephp_call, packed_method_callbacks_rebind_objects_and_coexist_with_string_callables) {
    eval(R"PHP(
        class PhpxArrayMethod {
            public function __construct(public int $id) {}
            public function addId(int $x): int { return $this->id + $x; }
            public function other(int $x): int { return $this->id - $x; }
            private function hidden(int $x): int { return -1; }
            public function __call(string $method, array $args): int { return 100 + $args[0]; }
        }
        class PhpxArrayOverride extends PhpxArrayMethod {
            public function addId(int $x): int { return 10 * $this->id + $x; }
        }
        function phpx_array_plain(int $x): int { return $x * 2; }
    )PHP");

    FunctionCallCacheSlot cache;
    Variant weak;
    {
        Variant first = eval("return new PhpxArrayMethod(7);");
        weak = call("WeakReference::create", {first});
        EXPECT_EQ(typephp_call_cached(Array{first, "addId"}, cache, VarList{3}).toInt(), 10);
    }
    EXPECT_TRUE(weak.call("get").isNull());

    Variant second = eval("return new PhpxArrayMethod(9);");
    Variant child = eval("return new PhpxArrayOverride(4);");
    EXPECT_EQ(typephp_call_cached(Array{second, "addId"}, cache, VarList{3}).toInt(), 12);
    EXPECT_EQ(typephp_call_cached(Array{second, "other"}, cache, VarList{3}).toInt(), 6);
    EXPECT_EQ(typephp_call_cached(Array{child, "addId"}, cache, VarList{3}).toInt(), 43);
    EXPECT_EQ(typephp_call_cached(Array{second, "hidden"}, cache, VarList{3}).toInt(), 103);
    EXPECT_EQ(typephp_call_cached(Array{second, "ADDID"}, cache, VarList{3}).toInt(), 12);
    EXPECT_EQ(typephp_call_cached("phpx_array_plain", cache, VarList{3}).toInt(), 6);
    EXPECT_EQ(typephp_call_cached(Array{child, "addId"}, cache, VarList{3}).toInt(), 43);
    EXPECT_EQ(typephp_call_cached("phpx_array_plain", cache, VarList{4}).toInt(), 8);
    EXPECT_EQ(typephp_call_cached("abs", cache, VarList{-3}).toInt(), 3);
    EXPECT_EQ(typephp_call_cached(Array{child, "addId"}, cache, VarList{4}).toInt(), 44);
    EXPECT_EQ(typephp_call_cached("phpx_array_plain", cache, VarList{5}).toInt(), 10);
    cache.reset();
    EXPECT_EQ(typephp_call_cached(Array{second, "addId"}, cache, VarList{3}).toInt(), 12);
}

TEST(typephp_call, rejects_invalid_callbacks_receivers_and_scopes) {
    FunctionCallCacheSlot function_cache;
    try_call([&]() { (void) typephp_call_cached("phpx_missing_callback", function_cache); }, "Invalid callback");

    MethodCallCacheSlot method_cache;
    try_call([&]() { (void) typephp_call_method_cached(42, "run", method_cache); }, "call method `run` on int");

    Variant object = eval("return new stdClass();");
    CallableScope invalid_scope{nullptr, nullptr, nullptr};
    try_call(
        [&]() { (void) typephp_call_method_scoped_cached(object, "run", invalid_scope, method_cache); },
        "Explicit callable scope must not be null");
}

TEST(typephp_call, closure_fast_path_preserves_binding_named_arguments_and_references) {
    Variant bound = eval(R"PHP(
        class PhpxCachedClosureBase {
            protected int $value = 10;
            public function make(): Closure {
                return function (int $increment): string {
                    return static::class . ':' . ($this->value + $increment);
                };
            }
        }
        class PhpxCachedClosureChild extends PhpxCachedClosureBase {}
        return (new PhpxCachedClosureChild())->make();
    )PHP");
    FunctionCallCacheSlot cache;
    Array named_args;
    named_args.set("increment", 4);
    std::array<Variant, 0> no_positional_args{};
    EXPECT_EQ(typephp_call_cached(bound, cache, no_positional_args, named_args.array()).toString(),
              "PhpxCachedClosureChild:14");

    Variant by_reference = eval("return static function (int &$value): int { return ++$value; };");
    Variant value = 20;
    Reference reference = value.toReference();
    std::array<Variant, 1> args{&reference};
    EXPECT_EQ(typephp_call_cached(by_reference, cache, args).toInt(), 21);
    EXPECT_EQ(value.toInt(), 21);
}

TEST(typephp_call, closure_dispatch_uses_the_current_capture_after_exceptions_and_string_calls) {
    Variant factory = eval("return static fn (int $n) => static fn () => $n;");
    FunctionCallCacheSlot cache;
    Variant first = typephp_call_cached(factory, cache, VarList{11});
    Variant second = typephp_call_cached(factory, cache, VarList{22});
    Variant throwing = eval("return static function () { throw new RuntimeException('callback failed'); };");
    const uint32_t references = GC_REFCOUNT(throwing.object());

    EXPECT_EQ(typephp_call_cached(first, cache).toInt(), 11);
    try_call([&]() { (void) typephp_call_cached(throwing, cache); }, "callback failed");
    EXPECT_EQ(GC_REFCOUNT(throwing.object()), references);
    EXPECT_EQ(typephp_call_cached(second, cache).toInt(), 22);
    EXPECT_EQ(typephp_call_cached("strlen", cache, VarList{"abc"}).toInt(), 3);
    EXPECT_EQ(typephp_call_cached(first, cache).toInt(), 11);
}

TEST(typephp_call, explicit_closure_invoke_preserves_binding_references_and_lifetime) {
    Variant bound = eval(R"PHP(
        class PhpxExplicitInvokeBase {
            protected int $value = 10;
            public function make(): Closure {
                return function (int $increment): string {
                    return static::class . ':' . ($this->value + $increment);
                };
            }
        }
        class PhpxExplicitInvokeChild extends PhpxExplicitInvokeBase {}
        return (new PhpxExplicitInvokeChild())->make();
    )PHP");
    Variant reference_closure = eval("return static function (int &$value): int { return ++$value; };");
    Variant internal = eval("return Closure::fromCallable('strlen');");
    MethodCallCacheSlot cache;
    const uint32_t references = GC_REFCOUNT(reference_closure.object());
    EXPECT_EQ(typephp_call_method_cached(bound, "__INVOKE", cache, VarList{4}).toString(),
              "PhpxExplicitInvokeChild:14");

    Variant value = 20;
    Reference reference = value.toReference();
    EXPECT_EQ(typephp_call_method_cached(reference_closure, "__invoke", cache, VarList{&reference}).toInt(), 21);
    EXPECT_EQ(value.toInt(), 21);
    Array named_args;
    named_args.set("value", reference);
    EXPECT_EQ(typephp_call_method_cached(reference_closure, "__invoke", cache, VarList{}, named_args.array()).toInt(), 22);
    EXPECT_EQ(value.toInt(), 22);
    EXPECT_EQ(typephp_call_method_cached(internal, "__invoke", cache, VarList{"abc"}).toInt(), 3);

    auto *scope_ce = getClassEntry("PhpxExplicitInvokeBase");
    CallableScope scope{getMethod(scope_ce, "make"), scope_ce, nullptr};
    EXPECT_EQ(typephp_call_method_scoped_cached(reference_closure, "__invoke", scope, cache, VarList{&reference}).toInt(), 23);
    EXPECT_EQ(value.toInt(), 23);

    EXPECT_EQ(typephp_call_closure(bound, VarList{4}).toString(), "PhpxExplicitInvokeChild:14");
    EXPECT_EQ(typephp_call_closure(reference_closure, VarList{&reference}).toInt(), 24);
    EXPECT_EQ(value.toInt(), 24);
    EXPECT_EQ(typephp_call_closure(reference_closure, VarList{}, named_args.array()).toInt(), 25);
    EXPECT_EQ(value.toInt(), 25);
    Args unpacked;
    unpacked.append(&reference);
    EXPECT_EQ(typephp_call_closure(reference_closure, unpacked).toInt(), 26);
    EXPECT_EQ(value.toInt(), 26);
    EXPECT_EQ(typephp_call_closure(internal, VarList{"abc"}).toInt(), 3);
    Variant zero = eval("return static fn(): int => 42;");
    EXPECT_EQ(typephp_call_closure(zero).toInt(), 42);
    try_call([&]() { (void) typephp_call_closure(nullptr); }, "call method `__invoke` on null");
    Variant invalid = eval("return new stdClass();");
    try_call([&]() { (void) typephp_call_closure(invalid); }, "requires a Closure receiver");
    EXPECT_EQ(GC_REFCOUNT(reference_closure.object()), references);
}

TEST(typephp_call, guarded_receiver_requires_exact_non_lazy_class_and_pins_the_object) {
    eval(R"PHP(
        class PhpxGuardBase {
            public int $id = 7;
            public function read(): int { return $this->id; }
        }
        class PhpxGuardChild extends PhpxGuardBase {
            public function read(): int { return 9; }
        }
    )PHP");
    auto *base = getClassEntry("PhpxGuardBase");
    Variant child = eval("return new PhpxGuardChild();");
    Variant lazy = eval("return (new ReflectionClass(PhpxGuardBase::class))->newLazyGhost(static function ($o) {});");
    EXPECT_FALSE(matchMethodReceiver(nullptr, base).isObject());
    EXPECT_FALSE(matchMethodReceiver(child, base).isObject());
    EXPECT_FALSE(matchMethodReceiver(lazy, base).isObject());
    EXPECT_TRUE(zend_object_is_lazy(lazy.object()));

    Variant original = eval("return new PhpxGuardBase();");
    Variant weak = call("WeakReference::create", {original});
    {
        auto receiver = matchMethodReceiver(original, base);
        original = child;
        ASSERT_TRUE(receiver.isObject());
        EXPECT_EQ(receiver.call("read").toInt(), 7);
    }
    EXPECT_TRUE(weak.call("get").isNull());
}

TEST(typephp_call, method_cache_guards_class_name_and_magic_trampolines) {
    eval(R"PHP(
        class PhpxCachedMethodFirst {
            public function run(int $value): string { return 'first:' . $value; }
        }
        class PhpxCachedMethodSecond {
            public function run(int $value): string { return 'second:' . $value; }
        }
        class PhpxCachedMagicMethod {
            public function __call(string $name, array $args): string {
                return 'magic-' . $name . ':' . $args[0];
            }
        }
    )PHP");

    Variant first = eval("return new PhpxCachedMethodFirst();");
    Variant second = eval("return new PhpxCachedMethodSecond();");
    Variant magic = eval("return new PhpxCachedMagicMethod();");
    MethodCallCacheSlot cache;

    EXPECT_EQ(typephp_call_method_cached(first, "run", cache, VarList{1}).toString(), "first:1");
    EXPECT_EQ(typephp_call_method_cached(first, "run", cache, VarList{2}).toString(), "first:2");
    EXPECT_EQ(typephp_call_method_cached(second, "run", cache, VarList{3}).toString(), "second:3");
    EXPECT_EQ(typephp_call_method_cached(magic, "missing", cache, VarList{4}).toString(), "magic-missing:4");
    EXPECT_EQ(typephp_call_method_cached(second, "run", cache, VarList{5}).toString(), "second:5");
    EXPECT_EQ(typephp_call_method_cached(first, "run", cache, VarList{6}).toString(), "first:6");
}

TEST(typephp_call, scoped_method_cache_guards_lexical_and_called_scope) {
    eval(R"PHP(
        class PhpxScopedCachedMethod {
            public function scopeAnchor(): void {}
            private function hidden(int $value): string { return 'private:' . $value; }
            public function visible(): string { return 'public'; }
            public function __call(string $name, array $args): string {
                return 'magic-' . $name . ':' . $args[0];
            }
        }
        class PhpxScopedCachedForeign {
            public function scopeAnchor(): void {}
        }
    )PHP");

    Variant target = eval("return new PhpxScopedCachedMethod();");
    auto *target_ce = getClassEntry("PhpxScopedCachedMethod");
    auto *foreign_ce = getClassEntry("PhpxScopedCachedForeign");
    CallableScope target_scope{getMethod(target_ce, "scopeAnchor"), target_ce, target.object()};
    CallableScope foreign_scope{getMethod(foreign_ce, "scopeAnchor"), foreign_ce, nullptr};
    MethodCallCacheSlot cache;

    EXPECT_EQ(typephp_call_method_scoped_cached(target, "hidden", target_scope, cache, VarList{1}).toString(), "private:1");
    EXPECT_EQ(typephp_call_method_scoped_cached(target, "visible", target_scope, cache).toString(), "public");
    EXPECT_EQ(typephp_call_method_scoped_cached(target, "hidden", target_scope, cache, VarList{2}).toString(), "private:2");
    EXPECT_EQ(typephp_call_method_cached(target, "hidden", cache, VarList{3}).toString(), "magic-hidden:3");
    EXPECT_EQ(typephp_call_method_scoped_cached(target, "hidden", foreign_scope, cache, VarList{4}).toString(),
              "magic-hidden:4");
    EXPECT_EQ(typephp_call_method_scoped_cached(target, "visible", foreign_scope, cache).toString(), "public");
    EXPECT_EQ(typephp_call_method_scoped_cached(target, "hidden", foreign_scope, cache, VarList{5}).toString(),
              "magic-hidden:5");
    cache.reset();
    EXPECT_EQ(typephp_call_method_cached(target, "hidden", cache, VarList{6}).toString(), "magic-hidden:6");
}

TEST(typephp_call, scoped_method_cache_becomes_polymorphic_when_scope_changes) {
    eval(R"PHP(
        class PhpxScopedPolymorphicMethod {
            public function scopeAnchor(): void {}
            private function hidden(int $value): string { return 'private:' . $value; }
            public function __call(string $name, array $args): string {
                return 'magic-' . $name . ':' . $args[0];
            }
        }
        class PhpxScopedPolymorphicForeign {
            public function scopeAnchor(): void {}
        }
    )PHP");

    Variant target = eval("return new PhpxScopedPolymorphicMethod();");
    auto *target_ce = getClassEntry("PhpxScopedPolymorphicMethod");
    auto *foreign_ce = getClassEntry("PhpxScopedPolymorphicForeign");
    CallableScope target_scope{getMethod(target_ce, "scopeAnchor"), target_ce, target.object()};
    CallableScope foreign_scope{getMethod(foreign_ce, "scopeAnchor"), foreign_ce, nullptr};
    MethodCallCacheSlot cache;

    EXPECT_EQ(typephp_call_method_scoped_cached(target, "hidden", target_scope, cache, VarList{1}).toString(),
              "private:1");
    EXPECT_EQ(typephp_call_method_scoped_cached(target, "hidden", foreign_scope, cache, VarList{2}).toString(),
              "magic-hidden:2");
    EXPECT_EQ(typephp_call_method_scoped_cached(target, "hidden", target_scope, cache, VarList{3}).toString(),
              "private:3");
}

TEST(typephp_call, magic_trampoline_dereferences_prepared_reference_arguments) {
    eval(R"PHP(
        class PhpxCachedReferenceDispatch {
            public function mutate(array &$events): void { $events[] = 'real'; }
            public function __call(string $name, array $args): void {
                if (array_key_exists(0, $args)) {
                    $args[0][] = 'magic-positional';
                }
                if (array_key_exists('events', $args)) {
                    $args['events'][] = 'magic-named';
                }
            }
        }
    )PHP");

    Variant target = eval("return new PhpxCachedReferenceDispatch();");
    MethodCallCacheSlot cache;

    Array real_events;
    Reference real_reference = real_events.toReference();
    typephp_call_method_cached(target, "mutate", cache, VarList{&real_reference});
    ASSERT_EQ(real_events.count(), 1);
    EXPECT_STREQ(real_events.get(0).toCString(), "real");

    Array positional_events;
    Reference positional_reference = positional_events.toReference();
    typephp_call_method_cached(target, "missing", cache, VarList{&positional_reference});
    EXPECT_TRUE(positional_events.empty());

    Array named_events;
    Reference named_reference = named_events.toReference();
    Array named_args;
    named_args.set("events", named_reference);
    typephp_call_method_cached(target, "missing", cache, VarList{}, named_args.array());
    EXPECT_TRUE(named_events.empty());
}

TEST(typephp_call, call_caches_accept_indirect_receivers_and_names) {
    eval(R"PHP(
        class PhpxIndirectCachedCall {
            public function run(int $value): string { return 'run:' . $value; }
        }
        function phpx_indirect_cached_function(int $value): string { return 'function:' . $value; }
    )PHP");

    Array values;
    values.set("object", eval("return new PhpxIndirectCachedCall();"));
    values.set("method", "run");
    values.set("function", "phpx_indirect_cached_function");
    Variant object = values.item("object", true);
    Variant method = values.item("method", true);
    Variant function = values.item("function", true);
    ASSERT_TRUE(object.isIndirect());
    ASSERT_TRUE(method.isIndirect());
    ASSERT_TRUE(function.isIndirect());

    MethodCallCacheSlot method_cache;
    EXPECT_EQ(typephp_call_method_cached(object, method, method_cache, VarList{1}).toString(), "run:1");
    EXPECT_EQ(typephp_call_method_cached(object, method, method_cache, VarList{2}).toString(), "run:2");

    FunctionCallCacheSlot function_cache;
    EXPECT_EQ(typephp_call_cached(function, function_cache, VarList{3}).toString(), "function:3");
    EXPECT_EQ(typephp_call_cached(function, function_cache, VarList{4}).toString(), "function:4");
}
