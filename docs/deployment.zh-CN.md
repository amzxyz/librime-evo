# 插件部署接口

EVO 支持插件参与统一的资源编译和部署生命周期，无需修改内核的部署代码。

## 1. 注册编译器

插件实现 `BuildCompiler`，在模块初始化时注册对应的 `build/<type>`。例如纠错插件：

```cpp
#include <rime_api.h>
#include <rime/config.h>
#include <rime/config/resource_config.h>
#include <rime/deployer.h>
#include <rime/lever/build_compiler.h>
#include <rime/registry.h>

using namespace rime;

// 由插件实现实际的资源构建逻辑。
bool BuildCorrector(const path& table, const path& output);

class CorrectorCompiler : public BuildCompiler {
 public:
  explicit CorrectorCompiler(Deployer* deployer) : deployer_(deployer) {}

  bool Collect(const BuildRequest& request, BuildPlan* plan) override {
    vector<BuildResource> resources;
    if (!ReadBuildResources(request.config, &resources))
      return false;
    for (const auto& resource : resources) {
      if (resource.type != "corrector")
        continue;
      auto value = resource.definition->GetValue("dictionary");
      if (!value)
        return false;
      string dictionary = value->str();
      if (!ResolveResourceReference(request.config, "dictionary", &dictionary))
        return false;

      const string id = "corrector:" + resource.name;
      const string output = resource.name + ".corrector.bin";
      const path table = deployer_->staging_dir / (dictionary + ".table.bin");
      const path target = deployer_->staging_dir / output;

      // 任务 ID、预计峰值内存（字节）、编译函数。
      CompileUnit unit(id, 16 * 1024 * 1024, [table, target]() {
        return BuildCorrector(table, target);
      });
      unit.AddOutput(output);
      plan->AddUnit(std::move(unit), request.schema_id);
      plan->AddDependency("dictionary:" + dictionary, id);
    }
    return true;
  }

 private:
  Deployer* deployer_;
};

static void rime_corrector_initialize() {
  Registry::instance().Register(
      "build/corrector", new Component<CorrectorCompiler>);
}

static void rime_corrector_finalize() {}

RIME_REGISTER_DEPLOYER_MODULE(corrector)
```

`RIME_REGISTER_DEPLOYER_MODULE` 使已链接或加载的插件也能在独立部署进程中初始化。已有自定义模块也可设置 `module->load_for_deployment = True`。部署模块的初始化不应依赖运行时 gear。

## 2. 方案配置

```yaml
build:
  $example_pinyin:
    type: dictionary
  $example_corrector:
    type: corrector
    dictionary: $example_pinyin
```

部署时按 `type: corrector` 查找注册的 `build/corrector`，收集任务并统一调度。本例依赖本次部署中的 `dictionary:example_pinyin` 任务，词库编译成功后才构建纠错资源。依赖与注册顺序无关；前置任务失败时，依赖任务自动跳过。

## 3. 编译接口

| 接口 | 作用 |
| --- | --- |
| `BuildCompiler::Collect()` | 读取配置并收集编译任务 |
| `BuildCompiler::Prepare()` | 编译前准备 |
| `BuildCompiler::Finish()` | 编译结束后清理 |
| `BuildPlan::AddUnit()` | 添加任务并记录所属方案 |
| `CompileUnit::AddOutput()` | 声明产物，同文件写入自动串行 |
| `BuildPlan::AddOwner()` | 为共享任务添加方案归属 |
| `BuildPlan::AddAlias()` | 为共享任务注册其他资源 ID |
| `BuildPlan::AddDependency()` | 声明任务依赖 |

每个编译命名空间在一次部署中只有一个编译器实例。上例仅展示单个资源的注册方式；多个方案共享资源时，应由编译器合并同名同定义的任务，并记录各方案归属。编译器自行处理输入校验、增量判断和原子写入。`BuildRequest` 仅在 `Collect()` 调用期间有效，任务应按值保存必要数据。

## 4. 部署通知

仅需要感知部署过程的插件，也可以订阅 `Deployer` 的同步通知，不必注册编译器。

```cpp
#include <rime/service.h>
#include <rime/deployer.h>

auto& deployer = rime::Service::instance().deployer();

// 在模块初始化时连接，并保存 connection；在模块卸载时 disconnect。
auto before = deployer.before_deploy().connect(
    [](rime::Deployer*, const rime::vector<rime::string>& schema_ids) {
      // 方案配置编译前，准备源文件或配置。
    });

auto after = deployer.after_deploy().connect(
    [](rime::Deployer*, const rime::DeploymentResult& result) {
      // 全部编译任务和清理结束后，检查部署结果。
      // result.success
      // result.successful_schemas
      // result.failed_schemas
    });
```

通知按部署批次触发，而非逐个方案触发。不要在通知中重入部署、保留事件参数引用或执行应纳入调度的资源编译。

接口定义：[BuildCompiler](../src/rime/lever/build_compiler.h)、[CompileUnit](../src/rime/lever/compile_unit.h)、[Deployer](../src/rime/deployer.h)。[English documentation](deployment.md).

## 前端部署结果与预热

维护线程结束后，前端可调用 `get_deployment_result` 读取本轮方案部署结果，并使用 `free_deployment_result` 释放。未执行方案部署、选择阶段失败或结果尚未就绪时返回 false；方案编译成功并不等同于运行时资源完整。只有当前方案明确成功、其他方案明确失败且没有独立维护任务失败（`deployment_has_other_failure`）时，前端才可将整体失败降级为部分失败提示。

`get_initial_schema` 使用 Switcher 的真实初始方案选择规则，不需要创建会话。空闲时调用 `prewarm_schema(nullptr, &paths)`，通过原生资源工厂准备该方案实际使用的只读词典、Prism、辅助码、Rewrite 和语言模型。返回的是实际映射文件的绝对路径，可交给有内存预算、可取消的后台 I/O 预读；使用 `free_string_list` 释放路径。预热是可选优化，不启动部署、不创建会话、不打开 UserDB，不承担运行时完整性认证。只保留一个预热方案的资源，跨输入会话复用，直至 `release_prewarm`、下次部署前或 finalize。调用预热与会话操作应在同一引擎所有者线程串行完成；活跃会话时不重复创建预热对象。

## 具名编译资源与运行时变量

方案可用 `$name` 声明、引用编译资源。部署在处理完原有 patch 后校验资源类型和作用域，再链接到编译计划。资源名不含美元符号，原有二进制格式不变。

```yaml
build:
  $example:
    type: dictionary
    prism:
      $full:
        - derive/^zh/z/
      $double:
        __patch: example_algebra:/双拼
  $aux_code:
    type: auxiliary
    aux:
      $aux_example:
        __patch: example_algebra:/辅助码
  $emoji:
    type: rewrite
    files:
      - data/emoji.txt

runtime_settings:
  input_types:
    label: 输入方式
    type: prism
    mode: single
    default: $full
    values:
      - {value: $full, label: 全拼}
      - {value: $double, label: 双拼}
  aux_types:
    label: 辅助码
    type: auxiliary
    mode: single
    default: $aux_example
    values:
      - {value: $aux_example, label: 辅助码}

translator:
  dictionary: $example
  prism: ${input_types}
  aux: ${aux_types}

emoji:
  data: $emoji
  option: emoji
```

`$name` 是静态资源符号；`${name}` 是完整值的运行时变量引用，不执行字符串插值。Prism 在所属词典中解析；辅助码与 Rewrite 在方案内解析。词典的 `prism` 可直接写规则列表，也可写具名规则组；辅助码的 `aux` 声明具名组。编译时构建全部资源，不依赖用户当前选择。插件按 `build/<type>` 注册编译器，使用 ReadBuildResources 读取资源声明，不再按旧分类路径读取。

共键方案可在上例的 `build/$aux_code` 下加 `key_xlit: "rx>ez"`。左右两侧为等长的可见 ASCII 键序列，源键不可重复。这里把原码 `rx` 映射成 `ez`，大写派生码 `RX` 对应 `EZ`，未列出的键保持原样。转换作用于组规则生成的编码，逐字辅、词组辅和后置辅助共用映射，注释和 Lua 查询仍返回原码。

各布局共用同一组的 `<组名>.aux.bin`。部署为每个配置了映射的组另建 `<组名>.<映射校验值>.auxidx.bin`，只存键与原码编号的对应关系。未配置映射的方案直接读原表。分发预编译方案时请一并保留索引，缺失或过期时重新部署即可。

```yaml
patch:
  runtime_settings/input_types/fixed: $double
```

变量支持 boolean、single、multiple。分组使用映射，值域使用 value/label 列表并保留声明顺序。type 声明资源类型，不改变选项字段名。有效值优先级为 fixed、user.yaml 中合法的用户选择、default。fixed 禁止运行时修改，但不删除已经保存的用户选择。接口 get_settings/get_setting/select_setting 用于枚举和修改变量；get_setting_info 返回显示名称及 fixed 状态。普通 switches 和 option 不受影响。

单选设置改名时可指定 `migrate_from: 旧名称`。首次恢复时只迁移同一方案中仍有效的选项 ID，已有合法新值优先。旧名称下的 `fixed` 和 `default` 补丁仍可用于部署，原始 custom 文件保持不变。

运行时设置可用 `visible_if` 指定一个父设置。条件可以是单值或列表，列表中任意一项命中即可显示。多选父项检查包含关系。上级隐藏时下级也隐藏，部署时拒绝无效引用和循环依赖。修改后前端重新调用 `get_settings` 枚举。隐藏保留用户选择，实际生效条件由组件负责。

单选项的 `value` 可以引用另一个设置，内核沿选中的 `${变量}` 逐层解析。资源引用可以追加名称后缀，例如 `${aux_types}_indirect`。用 `id` 区分同源选项，默认值、可见条件、前端接口和 user.yaml 都使用选项 ID。省略 ID 时，引用选项以被引用的变量名作为 ID。部署会检查未选分支，拒绝循环、缺失引用、多选来源和资源类型不匹配。

当其他参数也需要跟随这一选择时，用 `select` 引用选择器，在 `values` 中按选项 ID 列出对应值。联动参数不单独显示或保存。运行时先准备所有受影响的资源，失败时保留原选择。

下例要求 `build` 已声明 `$demo` 和 `$demo_indirect` 两张表。两种辅助方式共用一份选表记录，反引号筛选始终使用原表。关闭时通过 `direct_aux_mode` 停用辅助输入。

```yaml
runtime_settings:
  aux_mode:
    label: 辅助方式
    type: auxiliary
    mode: single
    default: off
    values:
      - {id: direct, value: "${aux_types}", label: 直接辅助}
      - {id: indirect, value: "${aux_types}_indirect", label: 间接辅助}
      - {id: off, value: "${aux_types}", label: 关闭}
  aux_types:
    type: auxiliary
    mode: single
    values: [{value: $demo}]
    visible_if: {aux_mode: [direct, indirect]}
  aux_scope:
    mode: single
    values: [{value: char}, {value: word}]
    visible_if: {aux_mode: direct}
  effective_aux_scope:
    select: ${aux_mode}
    values: {direct: "${aux_scope}", indirect: char, off: off}
  enable_aux_yield:
    label: 出简让全
    mode: boolean
    visible_if: {aux_mode: [direct, indirect]}
    default: false

translator:
  aux: ${aux_mode}
  auxiliary_suffix:
    aux: ${aux_types}
  direct_aux_mode: ${effective_aux_scope}
  enable_aux_yield: ${enable_aux_yield}
```

每个脚本翻译器从自己的命名空间读取「出简让全」，默认关闭。逐字辅模式下，末尾追加一个辅助码字母，若新旧首选文字相同，且新列表前两项都是覆盖完整输入的不同字词，则交换这两项。按新列表确定次选，不调整组句、预测和前缀候选，也不写入手排记录。

模糊音变量是普通多选值域。仅在使用它的翻译器中声明 `fuzzy: ${fuzzy_types}`；编译时从转写规则自动提取条件 ID，运行时按当前 Prism 应用选择掩码。直接辅助模式可通过 `direct_aux_mode: ${aux_scope}` 引用单选变量，允许 off、char、word 三个值。未引用变量的普通静态设置保持原行为。

用户词学习模式可通过 `user_dict_mode: ${learning}` 引用值域为 auto、manual、off 的单选变量。切换前结束待提交的学习事务，再重建相关翻译器并刷新候选，保留原始输入及光标，不重新部署。
