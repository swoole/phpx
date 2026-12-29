<h1 align=center>
<img width="400" alt="Swoole Logo" src="logo.png" />
</h1>

[![Twitter](https://badgen.net/badge/icon/twitter?icon=twitter&label)](https://twitter.com/phpswoole)
[![Discord](https://badgen.net/badge/icon/discord?icon=discord&label)](https://discord.swoole.dev)
[![Build Status](https://github.com/matyhtf/phpx/workflows/libphpx/badge.svg)](https://github.com/matyhtf/phpx/actions?query=workflow%3Alibphpx)
[![License](https://img.shields.io/badge/license-apache2-blue.svg)](LICENSE)
[![Latest Release](https://img.shields.io/github/release/swoole/phpx.svg)](https://github.com/swoole/phpx/releases/)
[![Codecov](https://codecov.io/gh/swoole/phpx/branch/master/graph/badge.svg)](https://codecov.io/gh/swoole/phpx)

Zend API 的 C++ 封装库

[English](README.md)

## 系统要求

- PHP 8.4 或更高版本
- Linux/macOS/Windows
- GCC 9 或更高版本（支持 C++17）
- Composer

## 安装

### JSON 解码

64 位常规构建、sapi-static 和 full-static 默认启用随源码提供的
[simdjson](thirdparty/simdjson/PHPX.md)，可以离线构建。PHPX 自行将解析结果转换为
PHP 值，无需安装额外扩展。可在配置时使用 `-DPHPX_WITH_SIMDJSON=OFF` 关闭。

`php::fn::json_decode` 支持默认的 `stdClass` 模式和关联数组模式，均可使用 `JSON_THROW_ON_ERROR`。
其他解码选项、嵌套超过 128 层以及无法安全转换的输入均由 Zend 解码。
输入小于 2 MiB 时使用带填充的副本，仅在输入不超过 256 KiB 时缓存解析器缓冲区。
达到 2 MiB 时，临时解析器直接读取输入，转换 PHP 值前释放结构索引，返回前释放文档。
大文档临时缓冲区的预留量超过 PHP 剩余内存预算、
分配失败或超过 simdjson 容量时回退 Zend。原生缓冲区在 PHP 堆外分配，
`memory_limit` 不能限制进程的总内存峰值。

### 编译 libphpx.so

```shell
# 标准构建（Release 模式）
cmake .
make -j 4
sudo make install
sudo ldconfig
```

### Debug 模式（用于排查问题）

```shell
# 清理之前的构建
cmake --build . --target clean

# 配置 Debug 模式（包含调试符号和运行时检查）
cmake -DCMAKE_BUILD_TYPE=Debug .

# 编译
make -j 4
sudo make install
sudo ldconfig
```

**Debug 模式特性：**
- ✅ 生成完整的调试符号
- ✅ 禁用编译器优化，便于单步调试
- ✅ 启用运行时错误检查
- ✅ 更详细的编译输出信息

## 快速开始

### 创建新的扩展项目

```shell
mkdir test
cd test
composer require swoole/phpx
vendor/bin/phpx init
```

### 基本用法示例

以下是展示现代 PHPX 扩展开发的完整示例：

```cpp
#include "phpx_ext.h"

// 包含自动生成的 arginfo 头文件（由 gen_stub.php 生成）
BEGIN_EXTERN_C()
#include "your_extension_arginfo.h"
END_EXTERN_C()

using namespace php;
using namespace std;

// 使用 PHPX_METHOD 宏实现类方法
PHPX_METHOD(MyClass, __construct) {
    // 初始化对象属性
    _this.set("name", args[0].toString());
    _this.set("value", args[1].toInt());
    return nullptr;
}

PHPX_METHOD(MyClass, greet) {
    // 访问对象属性
    auto name = _this.get("name");
    auto value = _this.get("value");
    
    // 返回格式化字符串
    return "Hello, " + name.toStdString() + "! Value: " + to_string(value.toInt());
}

PHPX_METHOD(MyClass, processData) {
    // 使用 Array 类型
    Array input = args[0];
    Array result;
    
    // 迭代并转换
    for (auto &item : input) {
        result.append(item.value.toInt() * 2);
    }
    
    return result;
}

// 使用 PHPX_FUNCTION 宏实现函数
PHPX_FUNCTION(my_extension_func) {
    // Variant - 通用类型容器
    Variant str_var = "Hello PHPX";
    Variant int_var = 42;
    Variant float_var = 3.14159;
    
    // 数组操作
    Array arr;
    arr.set("name", "PHPX");
    arr.set("version", 8.2);
    arr.set("features", Array{"C++17", "Type-safe", "Modern API"});
    
    // 对象创建和方法调用
    Object datetime = newObject("DateTime");
    auto formatted = datetime.call("format", {"Y-m-d H:i:s"});
    
    // 通过通用调用 API 执行 PHP 函数
    php::call("var_dump", {arr});
    php::call("print_r", {datetime});
    
    // 文件操作
    auto content = php::call("file_get_contents", {"/etc/hosts"});
    if (content.isString()) {
        echo("File length: ", content.length(), "\n");
    }
    
    // 使用引用进行数组操作
    Array numbers{1, 2, 3, 4, 5};
    numbers.sort();
    numbers.appendValue(6);
    numbers.appendValue(7);
    numbers.appendValue(8);
    
    RETURN_STRING("PHPX Demo Completed!");
}

// 扩展入口点
PHPX_EXTENSION() {
    Extension *ext = new Extension("my_extension", "1.0.0");
    
    // 注册生命周期回调
    ext->onStart = [ext]() noexcept {
        // 注册常量
        ext->registerConstant("MY_EXT_VERSION", 10000);
        
        // 注册带方法的类
        Class *c = new Class("MyClass");
        c->addProperty("name", "", ZEND_ACC_PUBLIC);
        c->addProperty("value", 0, ZEND_ACC_PUBLIC);
        c->registerFunctions(class_MyClass_methods);  // 来自 arginfo 头文件
        ext->registerClass(c);
        
    };

    // 注册由 stub 生成的函数表
    ext->registerFunctions(ext_functions);
    
    // PHP info 页面配置
    ext->info({"my_extension support", "enabled"},
              {
                  {"author", "Your Name"},
                  {"version", ext->version},
                  {"github", "https://github.com/your/repo"},
              });
    
    return ext;
}
```

**核心特性：**
- **PHPX_METHOD/PHPX_FUNCTION**: 现代化宏，代码更简洁
- **Extension/Class API**: 面向对象的扩展注册方式
- **Lambda 回调**: 灵活的生命周期管理（`onStart`、`onShutdown` 等）
- **类型安全封装**: `Variant`、`Array`、`Object`、`String` 类
- **通用调用**: 使用 `php::call()` 和 `Object::call()` 调用 PHP 函数及方法
- **自动生成 arginfo**: 使用 `gen_stub.php` 生成类型信息

### 生成 ArgInfo 和函数入口

`phpx init` 会在当前 Composer 项目中生成 CMake 工程、`src/`、`include/`、
PHPT 冒烟测试和 README，同时从 PHP 开发包复制匹配的 `gen_stub.php`
到 `build/`、`run-tests.php` 到项目根目录，无需使用 `phpize`：

```shell
composer require swoole/phpx
vendor/bin/phpx init
vendor/bin/phpx build
sudo vendor/bin/phpx install
sudo vendor/bin/phpx enable
```

构建完成后，可使用 `phpx install`、`phpx enable` 和 `phpx disable`
复制扩展并修改 `php.ini`。`init` 默认使用 `PATH` 中的 `php-config`；
首次初始化可指定 `--php-config=/path/to/php-config`，之后可使用
`phpx switch /path/to/php-config` 切换 PHP 版本。

stub 文件固定放在 `src/*.stub.php`，生成的 `*_arginfo.h` 与 stub 位于同一
目录，均属于私有实现文件。`phpx install` 只发布显式放入 `include/` 的
C/C++ 公共头文件，安装目标为
`$(php-config --include-dir)/ext/<extension-name>/`；`src/` 下的头文件永不安装。

### 构建你的扩展

```shell
cd test
cmake .
make -j 4
make install
```

### 加载你的扩展

编辑 `php.ini` 并添加：
```ini
extension=test.so
```

### 测试你的扩展

创建测试文件 `test.php`：
```php
<?php
echo hello_world() . "\n";
?>
```

运行它：
```shell
php test.php
```

预期输出：
```
Hello, World!
```

## 高级用法

### 1. Variant 类型使用

Variant 是一个通用类型容器，可以持有任何 PHP 值：

```cpp
#include "phpx.h"

using namespace php;

// 创建不同类型的变量
Variant str_var = "Hello PHPX";
Variant int_var = 42;
Variant float_var = 3.14159;
Variant bool_var = true;
Variant null_var;

// 类型检查
if (str_var.isString()) {
    echo("String: ", str_var.toCString());
}

if (int_var.isInt()) {
    echo("Integer: ", int_var.toInt());
}

// 类型转换
auto str = int_var.toString();      // 转换为字符串
auto num = str_var.toInt();         // 转换为整数（如果不是数字则为 0）

// 比较
if (str_var.equals("Hello PHPX")) {
    echo("Match!");
}

// 序列化
Variant serialized = str_var.serialize();
Variant unserialized = serialized.unserialize();

// 使用 PHP 风格的选项限制对象还原。
Array options;
options.set("allowed_classes", false);
options.set("max_depth", 64);
Variant data_only = serialized.unserialize(options);
options.set("allowed_classes", Array{"MyData"});
Variant whitelisted = serialized.unserialize(options);
```

成员方法 `unserialize()` 默认允许对象，解析失败返回 `null`。
合法的序列化 `false` 仍返回 `false`；回调异常和无效选项异常会继续抛出。
`allowed_classes => false` 将对象还原为 `__PHP_Incomplete_Class`，不调用原类的反序列化钩子。

### 2. Array 类型使用

Array 为 PHP 数组提供了 C++ 封装，具有丰富的功能：

```cpp
#include "phpx.h"

using namespace php;

// 创建数组
Array arr;
arr.set("name", "PHPX");
arr.set("version", 8.2);
arr.set("features", Array{"C++17", "Type-safe", "Modern API"});

// 使用列表初始化
Array numbers{1, 2, 3, 4, 5};
Array map{{"key1", "value1"}, {"key2", "value2"}};

// 访问元素
auto name = arr.get("name");
auto first = numbers[0];

// 检查是否存在
if (arr.exists("name")) {
    echo("Name exists");
}

// 迭代数组
for (auto &item : arr) {
    echo(item.key, ": ", item.value, "\n");
}

// 数组操作
arr.append("new_element");          // 添加元素
arr.del("name");                    // 删除元素
auto count = arr.count();           // 获取数量
auto keys = arr.keys();             // 获取所有键

// 嵌套数组
Array nested;
nested.set("level1", Array{
    {"level2", Array{"deep_value"}}
});
auto deep = nested.item("level1").item("level2");

// 使用引用进行修改
Array nums{5, 2, 8, 1, 9};
Reference ref = nums.toReference();
php::sort(ref);                     // 原地排序
php::array_push(ref, 10, 11);       // 添加元素
```

原生数组的浮点型 key（例如 `Variant(1.9)`）会向零截断为整数键：`1.9` 转为 `1`，`-1.9` 转为 `-1`。
PHPX 不提供这一转换的精度丢失诊断（PHP 的 `E_DEPRECATED`）。字符串键 `"1.9"` 仍保留为字符串。
原生数组的 resource 键使用资源句柄整数；array/object 键抛出 `TypeError`，不调用对象的 `__toString()`。
`Object::offset*()` 直接传递原始键给 PHP，不做额外规范化。
`offsetSet(null, value)` 始终表示追加；写入空字符串键请使用 `offsetSet("", value)`。
详细差异见[键行为对比](docs/key-semantics-comparison.md)。

### 3. Object 类型使用

Object 封装了 PHP 对象并提供方法调用功能：

```cpp
#include "phpx.h"

using namespace php;

// 创建对象
Object datetime = newObject("DateTime");

// 调用方法
auto formatted = datetime.call("format", {"Y-m-d H:i:s"});
echo("Current time: ", formatted.toCString());

// 设置属性
Object stdclass = newObject("stdClass");
stdclass.set("name", "test");
stdclass.set("value", 42);

// 获取属性
auto name = stdclass.get("name");
auto value = stdclass.get("value");

// 检查属性是否存在
if (stdclass.exists("name")) {
    echo("Property exists");
}

// 带构造函数参数创建对象
Object arrayObj = newObject("ArrayObject", {
    Array{1, 2, 3, 4, 5}
});

// 调用方法并获取结果
auto count = arrayObj.call("count");
echo("Count: ", count.toInt());

// 静态方法调用
    auto result = callStaticMethod("DateTime", "createFromFormat", {
    "Y-m-d", "2024-01-01"
});
```

### 4. 调用 PHP 函数

PHP 函数统一通过通用的 `php::call()` API 调用。常用且具有类型安全快速路径的
函数，另外通过 `phpx_std.h` 中的 `php::fn` 提供。

```cpp
#include "phpx.h"
#include "phpx_std.h"

using namespace php;

Array data{{"name", "PHPX"}, {"version", 8.2}};
auto json = php::call("json_encode", {data});
auto decoded = php::call("json_decode", {json, true});
php::call("var_dump", {decoded});

// 优化过的标准库封装
auto digest = php::fn::md5("hello");
```

### 5. 调用内置类

使用 `newObject()`、`Object::call()` 和 `callStaticMethod()` 调用 PHP 类：

```cpp
#include "phpx.h"

using namespace php;

Object redis = newObject("Redis");
redis.call("connect", {"127.0.0.1", 6379});
redis.call("set", {"name", "PHPX"});
auto name = redis.call("get", {"name"});

auto date = callStaticMethod("DateTime", "createFromFormat", {
    "Y-m-d", "2024-01-01"
});
```

## 文档

更多详细文档请查看：
- [架构指南](docs/architecture.md)
- [API 参考](docs/api-reference.md)
- [快速入门](docs/quickstart.md)
- [测试指南](docs/testing-guide.md)
- [调试指南](docs/debugging-guide.md)

## 示例

查看 [examples 目录](examples/) 获取更多综合示例，包括：
- Bloom filter 实现
- 队列数据结构
- RocksDB 集成
- GTK 应用程序
- 以及更多！

## 语言

- [English](README.md)
- [中文](README-CN.md)

## 许可证

PHPX 是根据 [Apache License 2.0](LICENSE) 许可的开源软件。
