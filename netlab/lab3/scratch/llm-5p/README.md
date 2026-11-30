# Lab3：用 ns-3 模拟大模型训练中的五种并行策略

在本 Lab 中，我们将一起上手网络模拟器 ns-3，并用它模拟大模型训练中的通信。你会先搭建 GPU 的跨服务器网络，让数据通过 UDP 传输，再把计算和通信组织成五种训练并行策略。完成这些练习后，你应该能够读懂一个基本的 ns-3 程序，知道怎样配置网络、安排事件、记录消息的完成时间，并用代码来表示 LLM 分布式训练中计算与通信之间的相互依赖关系。

完成本 Lab 具备基本的 C++ 编程知识即可，Lab 中所需的 ns-3 和训练并行概念会在 Lab 文档与背景材料中介绍。即使你已经对此 Lab 中所涉及的知识已经十分熟悉，我们也推荐你先快速浏览一下背景材料中的内容，来确保我们对名词概念的使用是保持一致的。

Lab 文档分为三个部分：第一部分介绍 ns-3 和环境准备；第二部分带你读代码并完成练习；第三部分说明如何提交和测试。

## 一、ns-3 简介

### 1. 为什么需要网络模拟器？

设想你正在为大模型训练设计一种新的通信方案。你想知道：当几十张 GPU 同时交换数据时，流量会不会在某条链路上排队？一种并行策略在小规模下工作正常，扩大规模后还能正常完成吗？当网络内同时存在多条任务的流量时，我们该如何调度它们，从而获得最佳的传输性能？

最直接的办法是找一批 GPU 和交换机搭一个集群。不过由于成本原因，我们无法轻易接触到那么多的 GPU ，集群内部网络也未必允许你随意改动。即使设备齐全，反复搭建不同拓扑、调整带宽和时延，也会花费不少时间。这时，网络模拟器就派上用场了：我们用程序描述节点、链路、协议和流量，让模拟器计算它们如何交互。

模拟器让我们能够以较低成本尝试不同的网络条件，并在受控条件下重复运行同一个场景。当然，模拟结果取决于你建模了什么。本 Lab 会保留通信量、网络排队和任务依赖，但不会执行真正的矩阵运算，因此它能帮助你理解训练通信，却不能代替真实 GPU 集群的性能测量。

### 2. 什么是 ns-3？

ns-3 是一个开源的离散事件网络模拟器。本仓库使用 **ns-3.49**，主要代码由 C++ 编写。我们会使用其中的有线网络、IPv4 和 UDP 模型，以及事件调度和 Tracing 机制。你不需要读完所有模块，先认识下面这几个目录即可：

| 目录或文件 | 本 Lab 中你会用它做什么 |
|---|---|
| `examples/tutorial/` | 阅读和运行入门示例 |
| `scratch/llm-5p/` | 阅读本 Lab 的框架、完成作业和运行测试 |
| `src/core/` | 查找事件、时间、回调和属性机制的实现 |
| `src/network/` | 查找节点、数据包、设备和队列的实现 |
| `src/internet/` | 查找协议栈、IP 地址、路由和 UDP Socket 的实现 |
| `src/point-to-point/` | 查找点到点链路、设备与队列的实现 |
| `ns3` | 从命令行配置、编译和运行程序的入口 |

`./ns3 run program` 会在需要时先编译，再运行名为 `program` 的程序，不需要写 `.cc` 后缀。修改代码后通常只需要增量编译，不需要重新编译整个仓库。进一步阅读可以使用 ns-3 官方在线文档，按需要查阅。

- [Tutorial](https://www.nsnam.org/docs/tutorial/html/) 从入门示例讲起，可以重点阅读 Key Abstractions、A First ns-3 Script 和 Tracing。
- [Manual](https://www.nsnam.org/docs/manual/html/) 介绍事件调度、Attribute、Callback 和 Tracing 等机制。
- [API 文档](https://www.nsnam.org/docs/doxygen/) 用于查询具体类的方法、参数、属性和 TraceSource。

在线文档可能随版本更新，完成本 Lab 时以课程仓库提供的接口为准。查 Attribute 和 Trace 时，可以从相应类的 `GetTypeId()` 入手。`AddAttribute()` 列出属性名、说明、默认值和允许的类型。`AddTraceSource()` 列出事件名、说明和回调类型。想确认事件何时触发，可以顺着注册代码找到关联的成员变量，再查看代码在哪些地方调用它。父类注册的属性和 TraceSource 可以沿继承关系继续查找。

### 3. 离散事件模拟是怎么工作的？

ns-3 的事件队列可以看作一个按预定仿真时刻排序的优先队列。模拟器每次取出预定时刻最早的事件，先把当前仿真时间设为该事件的预定时刻，再执行它。

例如，在仿真时间为 0 时安排 5 us 后发包，发送事件的预定时刻就是 5 us。如果队列里还有更早的事件，模拟器会先执行它们。发包后，协议栈和链路会继续安排发送结束、报文到达等事件。如果接收方收到包后要计算 3 us，就可以在接收回调里安排一个从到达时刻起 3 us 后执行的计算完成事件。

仿真时钟在事件之间直接跳到下一个预定时刻，程序不用在现实中等上同样长的时间。因此，**仿真时间和程序实际运行了多久是两回事**。后面我们会用 `Simulator::Now()` 读取当前仿真时间。

### 4. 配置、编译并检查环境

本 Lab 始终在解压后的仓库根目录下执行命令，文档中的相对路径也以该目录为起点。在编写 Lab 时请使用课程下发的这份仓库，不需要额外下载其他版本。环境需要支持 C++23 的编译器、CMake >= 3.25 和 Python 3；GoogleTest 用于运行作业测试。本 Lab 默认参与构建，配置时需要准备好 GoogleTest 依赖。

需要注意的是，由于此 Lab 是于今年新增，因此我们使用了更新的 ns-3 版本。该原生版本要求 CMake 构建的最低版本为 3.25，因此你需要先确保本地的 CMake 版本为至少 3.25。经过检测 CMake 4.0.2 也可以成功编译并通过所有测试。

#### Step 0：安装 CMake

课程提供的镜像，或者 CLab上配置的主机在前面的 Lab 中，使用的系统为 Ubuntu 22.04 LTS，而该版本默认提供的CMake 版本为3.22，因此首先我们需要安装更新版本的 CMake 来构建此次 Lab。以下我们提供一个简单的安装方式：

1. 安装 pip

```bash
sudo apt install python3-pip
# 检查 pip 安装成功
python3 -m pip --version
```

2. 利用 pip 安装 CMake

```bash
python3 -m pip install --user cmake==<CMake版本号>
# 如 python3 -m pip install --user cmake==3.25.2（或 cmake==4.0.2）
# 把下载好的 CMake 加入环境变量中，也可以把该命令安装到 ~/.bashrc 中
export PATH="$HOME/.local/bin:$PATH"
# 检查 CMake 安装成功
which cmake
cmake --version
```

#### Step 1：配置 Lab

如果已经安装 GoogleTest >= 1.15，执行：

```bash
./ns3 configure --enable-examples --enable-tests
```

如果没有安装，可以允许构建系统下载固定版本 1.15.2，下载文件有 SHA256 校验：

```bash
./ns3 configure --enable-examples --enable-tests -- -DNS3LAB_FETCH_GTEST=ON
```

这两条命令按环境选择一条即可。离线环境可以指定已解压的 GoogleTest 源码目录：

```bash
./ns3 configure --enable-examples --enable-tests -- -DNS3LAB_FETCH_GTEST=ON -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=/absolute/path/to/googletest-1.15.2
```

其中 `/absolute/path/to/googletest-1.15.2` 需要替换为你机器上的实际路径。

如果要指定编译器，应在第一次配置时设置 `CC`、`CXX`。

#### Step 2：编译需要的程序

```bash
./ns3 build hello-simulator first llm-5p-tests llm-5p-demo
```

`llm-5p-demo` 是本 Lab 的混合训练模拟程序，入口在 `demo.cc`。它调用你在 `solution.cc` 里实现的方法，把五种并行方式的计算和通信放在一起跑一遍。刚拿到作业时，这个程序可以编译，直接运行会在尚未实现的 `Groups()` 处报 `TODO CP16: Groups`。实现过程中可以用 `llm-5p-tests` 逐项检查，做到 Exercise 9 时再运行 `llm-5p-demo`，看看整张任务图能否跑完。

第一次编译需要构建依赖模块，可能花费一些时间。后续修改 `solution.cc` 后，直接运行对应测试即可触发增量编译。我们不建议直接执行`./ns3 build`，这样会导致触发编译的文件会过多，可能会导致过长的编译时间。

#### Step 3：检查编译是否成功

```bash
./ns3 run hello-simulator
./ns3 run first
```

第一条命令应输出 `Hello Simulator`。第二条运行两节点 UDP Echo 示例。若构建配置未启用日志，示例可能没有收发日志。两个程序都能正常退出，就可以开始编写作业。

## 二、Lab 任务

### 1. 我们要模拟什么？

本 Lab 的主线是：先搭建 GPU 之间的网络，再让数据在网络上流动，最后组织出训练通信。首先我们看一下会用到的五种并行方式。现在不用记住所有细节，知道它们分别把什么工作分给了多张 GPU 就可以：

| 中文名称 | 英文全称与缩写 | 划分对象 |
|---|---|---|
| 数据并行 | Data Parallelism，DP | 不同训练样本 |
| 张量并行 | Tensor Parallelism，TP | 一层内部的张量与计算 |
| 流水线并行 | Pipeline Parallelism，PP | 模型的不同层 |
| 专家并行 | Expert Parallelism，EP | 不同专家子网络 |
| 上下文并行 | Context Parallelism，CP | 同一条序列的不同 token 块 |

如果这些名字还比较陌生，可以先阅读背景材料，再开始写 lab 。背景材料用两张 GPU 的例子解释每种并行在做什么，以及为什么一张 GPU 有时必须等另一张 GPU。

**完成作业不需要阅读论文或外部教程。** 背景材料会从训练流程讲起，带你理解每种并行为什么需要通信；回到题面，再对照具体接口和算法写代码即可。**但我们强烈推荐你确保背景材料中所涉及的知识都已经了解了之后，再来开始本 Lab 的实现。**背景材料的末尾我们还提供了部分选读资料，供同学们拓展相关知识。

在本 Lab 中，我们把一张 GPU 及其通信端点建模为一个 worker，多个 worker 组成一台逻辑服务器。外部网络采用两层 Leaf–Spine 拓扑。每个 worker 通过一条链路连到一台 Leaf 接入交换机。Spine 是骨干交换机，连接各个 Leaf，让接在不同 Leaf 下的 worker 可以互通。Leaf 和 Spine 由带 IPv4 路由表的 ns-3 节点模拟，根据目的 IP 地址转发报文。遇到多条等价路径时，框架在 Leaf 上通过 ECMP 为每条流选择一条路径。框架内我们还提供了机内互连，用来模拟同一台逻辑服务器里的 GPU 通信，这部分不需要你来实现。每个 worker 通过独立链路连到本机的交换节点。机内报文由 ns-3 的网络设备直接收发，经交换节点送到目标 worker。

根据上面的网络建模方式，本 Lab 中我们会模拟下面两种场景。你需要搭建各场景的外部拓扑，框架会按场景决定报文走哪条路径。

- **纯 Leaf–Spine 基线**。同一台逻辑服务器的 worker 接入同一个 Leaf。不同 worker 之间的报文都通过外部网络，以 UDP/IP 收发。
- **机内互连 + rail 接入**。不同服务器上本地 GPU 编号相同的 worker 接入同一个 Leaf。同一台服务器内的报文走机内互连，跨服务器报文走外部 UDP 网络。

对于计算任务，我们只记录耗时，执行器根据耗时安排计算完成事件。通信则通过报文收发模拟，机内互连和外部网络都会逐包模拟排队、串行发送和传播时延。作业场景按无丢包设计。

实际上，在真实的训练集群中，通常会用到高速互连和专门的传输机制：

- RDMA（Remote Direct Memory Access，远程直接内存访问）可以让网卡在预先注册并授权的内存缓冲区间直接传输数据，减少 CPU 搬运和内核拷贝的开销。
- NVLink 是 NVIDIA 的高速互连技术，可用于 GPU 之间直接传输数据，常见于服务器内的多 GPU 通信。NVSwitch 是连接多条 NVLink 的交换芯片，通过交换网络让多个 GPU 高速互通。TP 在层内频繁交换张量，通信往往会影响下一步计算，因此实际部署也通常优先把同一 TP group 放在有高速互连的同一服务器内。

背景材料第 11.3 节中我们介绍了这些机制。RDMA、NVLink 和 NVSwitch 在本 Lab 中仅作为背景知识，不需要你来进行实现。

### 2. 代码目录与实现范围

```text
scratch/llm-5p/
├── README.md                 # 本题面
├── BACKGROUND.md             # 零训练基础可读的 5D 并行背景
├── CMakeLists.txt            # Lab 构建入口
├── framework/                # 已提供的框架代码，无需修改
│   ├── model.h/.cc           # 接口、任务图、固定混合模板
│   └── runtime.h/.cc         # 机内与 UDP 收发、包头、发送节奏、任务执行器
├── solution.cc               # 作业实现文件，15 个 TODO 方法
├── tests/                    # 公开测试和辅助检查函数
└── demo.cc                   # 混合训练模拟程序的入口
```

作业实现统一写在 `solution.cc`。

### 3. 如何使用框架

运行一次训练通信模拟，我们需要先搭建网络、确定各个 GPU 的计算和通信顺序，再让模拟器执行这些操作。本 Lab 已经提供了执行模拟的框架，并将需要你完成的部分留在 `solution.cc` 的 15 个方法中。你可以先打开该文件看看这些方法的名字和参数，再结合后面的练习逐个实现。

为了让框架能调用你的代码，我们在 `framework/model.h` 中定义了一个名为 `Policy` 的抽象类。`solution.cc` 中的 `LabPolicy` 继承这个类，类内 15 个带有 `override` 的方法就是你完成的实现。注意你需要保留这些方法的签名和 `ns3::llmlab` 命名空间，不要修改它们。文件末尾已经提供 `MakePolicy()`，`llm-5p-demo` 和 `llm-5p-tests` 都用它创建 `LabPolicy`。

在构造并行策略时，你需要描述“哪个 GPU 先计算、之后发送什么、下一步要等待谁”。框架提供的 `Graph` 用一张任务图保存这些操作及其依赖，并把这张图传入你的并行方法，供你添加任务。在任务图构造好后，`Executor` 执行器负责安排计算和通信，`UdpNetwork` 负责通过机内设备或外部 UDP 收发报文。

按这个流程阅读代码时，可以在下面几个文件中查找对应内容。

| 文件 | 什么时候看 |
|---|---|
| `framework/model.h` | 查找待实现方法的参数、返回值和任务图接口。文件内还定义了描述消息的 `Transfer`，以及可直接复用的分片函数 `Split()`、坐标转 worker 编号的方法 `Mesh::Rank()`。 |
| `framework/model.cc` | 查看任务图和辅助函数的实现。`BuildHybrid()` 为 `llm-5p-demo` 构造混合训练任务图。 |
| `framework/runtime.h` | 查找 `Executor` 和 `UdpNetwork` 的接口。`UdpNetwork::Deliveries()` 返回消息交付记录，`UdpNetwork::MessageStatistics()` 返回消息统计。 |
| `framework/runtime.cc` | 调试执行过程时，查看`Executor`怎样启动任务、网络怎样发包和收包，以及框架何时调用你实现的分包、接收计数和 Trace 相关方法。 |

下面的 Exercise 1 会从 ns-3 的基本对象讲起，再用一个小例子介绍怎样添加任务和设置依赖。

### 4. 练习路线

| 练习 | 要做什么 | 涉及的方法 |
| --- | --- | --- |
| Exercise 1 | 阅读入门示例，认识 ns-3 和任务图接口 | 阅读练习 |
| Exercise 2 | 搭建两种外部网络拓扑 | `Topology()` |
| Exercise 3 | 初始化 UDP，处理分包、接收和消息统计 | `OpenSocket()`、`AttachMessageTrace()`、`RecordMessage()`、`Packetize()`、`Receive()` |
| Exercise 4 | 生成 Ring 集合通信的逐轮发送计划 | `ReduceScatter()`、`AllGather()` |
| Exercise 5 | 构造数据、张量和流水线并行任务图 | `Dp()`、`Tp()`、`Pp()` |
| Exercise 6 | 生成 AllToAllV 计划，构造专家并行任务图 | `AllToAll()`、`Ep()` |
| Exercise 7 | 构造上下文并行任务图 | `Cp()` |
| Exercise 8 | 根据并行度生成通信组 | `Groups()` |
| Exercise 9 | 跑一遍混合训练场景，检查各部分能否一起工作 | 使用已完成的方法 |

每个方法都在对应练习中说明参数、实现步骤和返回值。

**公开和隐藏检查点都保证输入符合各练习的参数约定。** 写实现时，可以直接假定这些约束成立。自己构造测试时，也按同样的约定选取输入。例如 `Packetize()` 收到的 `maxPayload` 一定在 1 到 1024 字节之间。

**范围内的边界值也要按题面处理。** 例如 `Packetize()` 的 `bytes` 可以为 0，此时应返回空向量。

### Exercise 1：解读 Codebase

本 Lab 中所有提供的结构共分为以下 3 类。在阅读下面的代码时，我们可以通过接口的来源来判断哪些是可以直接调用的，哪些需要你自己的实现。

| 接口来源 | 例子 | 在哪里查，怎么用 |
| --- | --- | --- |
| ns-3 自带的 API | `PointToPointHelper::Install()`、`Socket::Bind()`、`Simulator::Schedule()` | 直接调用，用于搭建链路、绑定 Socket 或安排事件。可查看 ns-3 官方文档或对应类的源码。 |
| Lab 框架提供的 API | `Graph::Compute()`、`Graph::Send()`、`Split()` | 直接调用，用于登记计算和通信任务，或计算各分片的大小。这三个接口都声明在 `framework/model.h` 中。 |
| Lab 框架定义、由你实现的接口 | `Policy::Topology()`、`Policy::Packetize()` | 接口声明在 `framework/model.h` 中。你在 `solution.cc` 的 `LabPolicy` 中实现，框架或测试会在需要时调用。 |

以搭建网络为例，框架会把已经创建的 worker、Leaf 和 Spine 节点传给你实现的 `Topology()`。你在里面调用 ns-3 的 API 安装协议栈、连接节点并分配 IPv4 地址，再用框架定义的 `Layout` 把 worker 地址和链路设备交回框架。

先不要急着写代码，你可以先打开  ns3 提供的官方示例`examples/tutorial/first.cc`，对照下面的介绍来认识一下 ns-3 是如何搭建拓扑，并安装协议栈和应用的。Trace 的连接方式可以结合后面提到的 `examples/tutorial/fifth.cc` 来进行学习。任务图小节会结合本 Lab 的 `demo.cc` 介绍框架调用过程，可以读到那里时再打开它。

下面的示例用于解释 API。片段默认使用了 `using namespace ns3;`；任务图示例还使用 `ns3::llmlab` 命名空间。独立尝试这些片段时，需要包含相应模块头文件；本节网络示例使用`ns3/core-module.h`、`ns3/network-module.h`、`ns3/internet-module.h`、`ns3/point-to-point-module.h`。

#### 1. 创建节点

主机和路由器在 ns-3 中都用 `Node` 表示，安装的协议和连接的设备决定它在场景中承担的角色。`NodeContainer::Create()` 创建一组节点，`NodeContainer::Get(i)` 取出 container 中下标为 `i` 的节点。

rank 是 worker 在本次模拟中的唯一全局编号。Exercise 2 中，框架按 rank 排列 `workers`，所以可以用 `workers.Get(rank)` 找到对应的节点。`Node::GetId()` 返回的是 ns-3 分配的节点编号。后续并行练习使用的 rank 由传入的 `group` 给出。

```cpp
NodeContainer nodes;
nodes.Create(2);
```

在 ns-3 中，你也会经常看到 `Ptr<Node>`、`Ptr<Socket>` 这样的类型。`Ptr<T>` 是 ns-3 的智能指针，通常通过 `->` 访问对象。

#### 2. 创建链路、安装协议栈和分配地址

网络设备 `NetDevice` 表示节点的一个网络接口，信道 `Channel` 表示设备之间的数据传输媒介。用一条 PointToPoint 链路连接两个节点，会在两端各创建一个设备，并用同一个信道连接它们。

下面的代码，我们沿用上面的 `nodes`，按 `first.cc` 的顺序创建链路、安装协议栈，再分配地址：

```cpp
PointToPointHelper link;
link.SetDeviceAttribute("DataRate", StringValue("1Gbps"));
link.SetDeviceAttribute("Mtu", UintegerValue(1500));
link.SetChannelAttribute("Delay", TimeValue(MicroSeconds(5)));
link.SetQueue("ns3::DropTailQueue<Packet>", "MaxSize", StringValue("65536p"));
auto devices = link.Install(nodes.Get(0), nodes.Get(1));

InternetStackHelper stack;
stack.Install(nodes);

Ipv4AddressHelper address;
address.SetBase("10.9.0.0", "255.255.255.0");
auto interfaces = address.Assign(devices);
Ipv4GlobalRoutingHelper::PopulateRoutingTables();
```

`InternetStackHelper` 为节点安装 IPv4、UDP 等协议组件。本 Lab 使用 IPv4 地址和 IPv4 路由进行 UDP 通信，可以使用默认的协议栈配置。分配地址时可以直接使用 `link.Install()` 返回的设备容器`NetDeviceContainer`。

这段代码用 `DataRate` 和 `Delay` 分别设置链路的带宽和传播时延，并用 `Mtu` 限制链路可承载的 IP 包大小。设备使用 DropTail 发送队列。`MaxSize` 设为 `65536p`，其中 `p` 表示按包计数，也就是最多允许 65536 个包在队列中等待发送。

`Ipv4AddressHelper::Assign()` 按设备容器中的顺序分配地址。在上面的例子中，两个设备依次得到 `10.9.0.1` 和 `10.9.0.2`。实现 Exercise 2 的 `Topology()` 时，每条链路先用 `Ipv4AddressHelper::SetBase()` 设置题面为它规定的子网，再分配两端的地址。

**Attribute 怎样配置对象**

上面的几个设置都作用于不同对象。每个对象类型通过 `GetTypeId()` 注册自己的 Attribute，其中 `AddAttribute()` 会声明属性名、默认值及允许的值类型。写代码时，可以从这几个入口查起。Attribute 通常用「属性名 + 包装后的值」传入。例如 `Mtu` 用 `UintegerValue(1500)`，`Delay` 用`TimeValue(MicroSeconds(5))`。`DataRate` 可以用 `DataRateValue(DataRate("1Gbps"))`，也可以像上面一样传入能被解析的 `StringValue("1Gbps")`。

| 接口 | 配置对象与示例 | 作用范围 |
|---|---|---|
| `helper.SetDeviceAttribute(name, value)` | `PointToPointNetDevice` 的 `DataRate`、`Mtu`，如 `"Mtu"` 和 `UintegerValue(1500)` | 该 Helper 随后创建的设备 |
| `helper.SetChannelAttribute(name, value)` | `PointToPointChannel` 的 `Delay`，如 `"Delay"` 和 `TimeValue(MicroSeconds(5))` | 该 Helper 随后创建的信道 |
| `helper.SetQueue(type, name, value)` | 队列类型与容量，如 `"ns3::DropTailQueue<Packet>"`、`"MaxSize"` 和 `StringValue("65536p")` | 该 Helper 随后创建的设备队列 |
| `object->SetAttribute(name, value)` | 当前对象支持写入的属性，如框架设置的 `FlowBasedEcmpRouting` | 当前对象 |
| `Config::SetDefault(fullName, value)` | 类型名与属性名，如 `"ns3::PointToPointNetDevice::Mtu"` 和 `UintegerValue(1500)` | 后续创建的对应类型对象的默认值 |

Exercise 2 可以先配置接入链路并调用 `Install()`，再修改带宽和时延来创建 Leaf–Spine 链路，先前安装的链路会保留各自的参数。

然后我们回到教程里的 `first.cc`，可以看到两行熟悉的设置：

```cpp
pointToPoint.SetDeviceAttribute("DataRate", StringValue("5Mbps"));
pointToPoint.SetChannelAttribute("Delay", StringValue("2ms"));
```

那么在这段代码之后接下来的 `Install()` 会创建两个发送速率为 5 Mbps 的设备，并用一个传播时延为 2 ms 的信道连接它们。顺着源码读，可以在 `PointToPointNetDevice::GetTypeId()` 里找到 `DataRate`，在 `PointToPointChannel::GetTypeId()` 里找到 `Delay`，然后我们也可以分别查看属性的默认值和允许的值类型。

#### 3. 安排事件与启动模拟

ns-3 通过事件队列推进仿真。`Simulator::Schedule()` 是最常用的事件调度接口。你可以用它指定从当前仿真时刻起，再过多久执行某个操作。调用 `Simulator::Run()` 后，模拟器按预定的仿真时间从前到后逐个执行队列中的事件。如果多个事件安排在同一时刻，就按进入队列的先后顺序执行。

调用 `Simulator::Schedule(delay, function, args...)` 会把事件安排在 `Simulator::Now() + delay`，到时调用 `function(args...)`。例如先在 `main()` 外定义一个普通函数：

```cpp
void
PrintEvent(std::string name)
{
    std::cout << "event " << name << " at "
              << Simulator::Now().GetMicroSeconds() << " us\n";
}
```

再在一个独立示例的 `main()` 中安排两次调用：

```cpp
Simulator::Schedule(MicroSeconds(5), &PrintEvent, std::string("A"));
Simulator::Schedule(MicroSeconds(2), &PrintEvent, std::string("B"));
Simulator::Stop(MicroSeconds(10));
Simulator::Run();
Simulator::Destroy();
```

尽管 A 先被安排，输出仍然是：

```text
event B at 2 us
event A at 5 us
```

这里的 `&PrintEvent` 是要执行的函数，后面的字符串是执行时传给它的参数。`Simulator::Schedule()` 也可以接收 lambda 函数。如果在仿真时间 2 us 时调用 `Simulator::Schedule(MicroSeconds(5), ...)`，事件会安排在 7 us。

| 接口 | 参数与返回值 |
|---|---|
| `Simulator::Schedule(delay, function, args...)` | `delay` 是 `Time` 类型的相对延迟，后面是函数及其参数。返回的 `EventId` 可以用于标识这个事件，上面的例子直接忽略返回值。 |
| `Simulator::Now()` | 返回当前仿真时间，类型为 `Time`。用 `GetSeconds()` 得到秒数，可用于计算 FCT 和有效吞吐率。 |

`Simulator::Stop()` 可以安排仿真在指定的延迟后停止。`Simulator::Destroy()` 用于在运行结束后清理仿真状态。

#### 4. 用 Socket 发送和接收 UDP 数据

本 Lab 用 UDP 模拟张量消息在外部网络上的传输。用 `Socket::CreateSocket()` 创建 UDP Socket，再用 `Socket::Bind()` 绑定本地地址和端口。绑定时可以用 `Ipv4Address::GetAny()` 接收发往该端口、目的地址为本节点任意 IPv4 地址的报文。发送时，用 `Socket::SendTo()` 指定目标地址和端口并发送一个 `Packet`。

接收时，先用 `Socket::SetRecvCallback()` 注册回调。Socket 有数据可读时，ns-3 会调用这个回调。本 Lab 的框架在 `UdpNetwork::Read()` 中用 `Socket::Recv()` 取出数据包。一次回调可能对应多个已经到达的包，所以代码会循环读取，直到接收队列为空。

ns-3 用 `Callback<返回类型, 参数类型...>` 表示回调，用 `MakeCallback()` 把函数或成员方法包装成回调对象。在 Exercise 3 中，`OpenSocket()` 的第三个参数 `receive` 就是框架传入的接收回调。它的类型是 `Callback<void, Ptr<Socket>>`，表示回调接收一个 `Ptr<Socket>` 参数，返回 `void`。

#### 5. 使用 Tracing 测量消息完成时间

在训练中，某个 stage 往往需要等到 activation 或 KV 全部到达才能开始下一步。 在实际性能测试中，我们想测量的是“一条消息交给发送器后，接收方多久才能收齐”，而不仅是设备发送过多少个包。

在 ns-3 中，Attribute 只是用于配置对象，Trace 才是用于观察对象在模拟过程中发生了什么。**TraceSource** 是对象公开的事件通知点，**TraceSink** 是你连接上去的回调。和查 Attribute 类似，可以在对象的 `GetTypeId()` 中找到 `AddTraceSource()`，从那里查通知的名字、触发含义和回调类型。

本 Lab 使用的两个 TraceSource 定义在 `framework/model.cc` 的 `MessageTrace::GetTypeId()` 中。框架中的 `MessageTrace` 对象提供 `MessageStart` 和 `MessageComplete` 两个通知，用于观察消息的开始和完成。
你不需要实现 TraceSource 或修改 ns-3 核心代码，只需要进行简单的连接、处理通知。

下面的例子可以帮助你理解回调的方式。`PrintMessage`函数定义放在 `main()` 外：

```cpp
void
PrintMessage(std::string phase, uint64_t id, Transfer message)
{
    std::cout << phase << " id=" << id
              << " time_us=" << Simulator::Now().GetMicroSeconds()
              << " payload_bytes=" << message.bytes << '\n';
}
```

创建 source 后，我们可以设置在事件发生前连接回调：

```cpp
auto source = CreateObject<MessageTrace>();
auto callback = MakeBoundCallback(&PrintMessage, std::string("start"));
bool connected = source->TraceConnectWithoutContext("MessageStart", callback);
```

TraceSource 要求的回调接收 `(uint64_t, Transfer)`。`MakeBoundCallback()` 预先绑定第一个参数 `phase`，然后剩余签名需要恰好符合要求。`WithoutContext` 表示 source 不额外传入路径字符串；我们持有具体对象，不需要解析全局 Config Path。连接后应检查返回值 `connected`。

| 接口 | 参数与返回值 |
|---|---|
| `ObjectBase::TraceConnectWithoutContext(name, callback)` | 在目标对象上调用。`name` 是该对象公开的 TraceSource 名称，`callback` 接收该事件携带的参数。连接成功返回 `true`。 |
| `MakeCallback(&Function)` | 把函数转为 ns-3 回调对象，函数签名要匹配事件要求。也可以用 `MakeCallback(&Class::Method, object)` 连接成员方法。 |
| `MakeBoundCallback(&Function, value)` | 预先绑定普通函数的前置参数，得到接收剩余参数的回调。 |

想试运行上面的 `MessageTrace` 片段，可以在连接成功后调用 `source->Start(1, Transfer{0, 1, 1024, 0})`，手动触发一次 `MessageStart`。`PrintMessage()` 会打印消息 ID、当前仿真时间和字节数。

我们也可以对照 ns-3 提供的`tutorial`里的 `fifth.cc`来进行学习理解。这个例子中，我们观察 TCP 发送端的拥塞窗口。连接回调的代码只有一行：

```cpp
ns3TcpSocket->TraceConnectWithoutContext("CongestionWindow", MakeCallback(&CwndChange));
```

每当窗口大小改变，TraceSource 就把旧值和新值传给 `CwndChange(uint32_t oldCwnd, uint32_t newCwnd)`。回调用 `Simulator::Now()` 读取仿真时间，并打印新值。这里的回调签名直接匹配事件，可以使用 `MakeCallback()`。

本 Lab 的外部流量走 UDP，这里借用的是连接 Trace 和记录事件的方式。运行本 Lab 的逐包仿真时，`UdpNetwork` 在消息进入发送队列时触发 `MessageStart`，在接收方收齐消息时触发 `MessageComplete`。事件触发后，回调会把消息 ID、消息信息和事件类型传给 `RecordMessage()`，并提供用来存放结果的 `MessageStats`。在运行过程中，可能有多条消息同时在途，也可能存在先发后到的情况，所以 `RecordMessage()` 要按消息 ID 配对开始和完成时刻，再计算 FCT 和有效吞吐率。

#### 6. 从 ns-3 事件到本 Lab 的任务图

在本 Lab 中，我们用以下接口往 `Graph` 中添加任务，来实现训练的并行策略。每次调用这些接口都会返回新增任务的 `TaskId`。`deps` 是该任务要等待的前置任务 ID 列表，`label` 是用来定位任务的字符串，具体格式见 Exercise 5 前的「任务标签与图结构约定」。

| 接口 | 登记的任务及参数 |
| --- | --- |
| `graph.Compute(rank, time, deps, label)` | 在指定全局 `rank` 上计算，`time` 是基础仿真时长。 |
| `graph.Send(transfer, deps, label)` | 发送一条逻辑消息，`transfer` 按 `Transfer{src, dst, bytes, chunk}` 填写。 |
| `graph.Collective(kind, group, bytes, deps, label)` | 在 `group` 内做集合通信，`kind` 指定操作类型，`bytes` 是完整张量大小。数据并行和张量并行用 `Kind::AllReduce`。 |
| `graph.Exchange(group, matrix, deps, label)` | 在 `group` 内做 AllToAllV，`matrix[i][j]` 是从 `group[i]` 发往 `group[j]` 的有效载荷字节数。 |

并行任务图最多使用 32 个 rank。传入的 `Group` 是有序列表，包含 1 到 32 个不同的 rank，编号可以不连续。各接口的 `bytes` 参数均以有效载荷字节数计，包头开销由框架另行计算。

假设 worker 0 计算 5 us 后，要把 1024 字节发送给 worker 1。可以这样描述这两个任务：

```cpp
Graph graph;
TaskId computeId = graph.Compute(0, MicroSeconds(5), {}, "example.compute");
TaskId sendId = graph.Send({0, 1, 1024, 0}, {computeId}, "example.send");
```

第一个任务的依赖列表为空。`{computeId}` 表示第二个任务要等第一个任务完成才能启动。此时 `graph.Send()` 只登记了一条消息，等执行器运行到这个任务时才会发送。如果接下来还要让 worker 1 用收到的数据计算，可以把 `sendId` 放进那次计算的依赖列表。

然后我们再对照 `demo.cc` 看一张完整的训练任务图怎样被构建和执行。`MakePolicy()` 创建 `solution.cc` 中的策略对象。`BuildHybrid(*policy, graph)` 调用策略里的分组和并行方法，把生成的任务加入同一张图。在逐包模拟模式下，程序根据所选场景创建 `UdpNetwork`，将它和任务图一起传给 `Executor`，再调用 `executor.Run()`。rail 场景会启用机内互连。选择 `--fixed=1` 时，程序向执行器传入空的网络指针，使用固定通信耗时后端。

想继续了解一次任务如何变成 ns-3 事件，可以顺着下面的路径读框架实现：

```text
并行方法调用 Graph::Compute / Send / Collective / Exchange
    -> Graph 保存任务及 deps
    -> Executor::Launch 检查哪些任务可以开始
    -> 计算任务：用 Schedule 安排完成事件
    -> 通信任务：交给 UdpNetwork::Send
    -> Pump 分批发包，机内设备或 UDP 收包后更新消息进度
    -> 完成后唤醒后继任务
```

读代码时，还要留意两处名字相同、含义不同的 `chunk`。在 Ring 集合通信中，`Transfer.chunk` 标识发送的是哪个张量分片。在上下文并行中，它表示 KV 块最初所属的组内位置。Exercise 3 的 `Receive()` 收到的 `chunk` 是框架写入包头的报文序号，从每条消息的第一个包重新编号。

#### 7. 框架怎样执行任务

`Executor`为每个任务记录还有几个前置任务没完成。一个任务结束时，只更新直接依赖它的任务。剩余依赖数降到 0 的任务进入就绪队列。计算任务还要等对应的 worker 空闲，同一 worker 同时最多执行一个计算任务。通信可以与计算重叠，零耗时计算合法。

例如下面的图表示两个 worker 独立计算，之后进行同步：

```cpp
auto a = graph.Compute(0, MicroSeconds(5), deps, "example.compute.0");
auto b = graph.Compute(1, MicroSeconds(5), deps, "example.compute.1");
auto end = graph.Collective(Kind::AllReduce, {0, 1}, 4096, {a, b}, "example.sync");
```

这里的同步任务 `end` 需要等待 `a` 和 `b` 都完成。

**不同 worker 可能使用不同的计算时间。** 默认示例为了便于理解，通常使用相同的基础计算时间，但同步逻辑也必须能应对慢 GPU。真实训练中，expert 收到的 token 数、流水线 stage 的工作量，以及 GPU 本身的计算能力都可能不同。快的 GPU 需要等待尚未就绪的数据，较慢的 stage 也可能拖慢整条流水线。背景材料第 1.5 节会进一步解释这些差异及其影响。

本 Lab 用 token 数体现 expert 的负载差异。`Executor`还支持为各 worker 设置固定的计算耗时倍数。

```text
实际计算耗时 = 任务图中的基础耗时 * 该 worker 的耗时倍数
```

执行器根据配置应用倍数，未指定的 worker 使用 1 倍。Lab 中的配置取 1 到 11 倍，倍数只影响计算时长。构图时填写各方法规定的基础时长和依赖即可。例如三个 worker 同时开始计算，分别需要 3、11、5 µs，同步就要等最慢的 worker 在 11 µs 算完。

执行 AllReduce 任务时，框架先调用 `ReduceScatter()`，再调用 `AllGather()`。执行 `Graph::Exchange()` 登记的任务时，框架用 `AllToAll()` 获取本轮要发送的消息。两种任务都由框架等待本轮的消息全部完成，再推进到下一轮。

> 到这里，你已经认识了本 Lab 需要的主要 ns-3 对象。后面可以边写边回来看对应小节，不必先背下所有 API。接下来我们先搭网络，让两个 worker 真正能互相发包。

### Exercise 2：为两种通信场景构建外部网络

在下面的 Leaf–Spine 小例子里，`w0` 到 `w3` 是收发数据的 worker，Leaf 和 Spine 负责转发。每个 worker 接到一个 Leaf，每个 Leaf 再接到所有 Spine。

```text
           Spine0       Spine1
             | \       / |
             |   \   /   |
             |     X     |
             |   /   \   |
             | /       \ |
           Leaf0        Leaf1
           /   \        /   \
         w0     w1     w2     w3
```

`w0` 发给同一 Leaf 下的 `w1` 时，报文只经过 `Leaf0`。发给另一个 Leaf 下的 `w2` 时，报文从 `Leaf0` 经由任意一台 Spine 转发给 `Leaf1`，再由 `Leaf1` 送到 `w2`。

#### 需要完成的工作

实现 `Topology(workers, leaves, spines, config)`。

**参数**

- `workers`、`leaves`、`spines` 是框架已经创建的三组节点，按各自编号排列。用 `workers.Get(r)` 获取 rank `r` 的节点，用 `leaves.Get(l)` 和 `spines.Get(s)` 获取对应的交换节点。
- `config` 是本次场景的配置。`workers`、`leaves`、`spines` 记录节点数，`gpusPerServer` 给出每台逻辑服务器的 GPU 数，`mode` 决定外部接入方式。`bandwidth`、`delay` 是 worker–Leaf 链路参数，`fabricBandwidth`、`fabricDelay` 是 Leaf–Spine 链路参数。`externalPacingFactor` 由框架的发送器读取。

**实现步骤**

为传入的节点安装协议栈、建立链路、分配地址，并配置全局路由。两种场景共用这个方法，rail 场景的机内设备由框架在本方法返回后安装。

**接入规则与示例规模**

以下示例使用 16 个 worker，对应 4 台逻辑服务器、每台 4 个 GPU，另有 4 个 Leaf、2 个 Spine。
`gpusPerServer` 表示每台逻辑服务器的 GPU 数量。服务器用于定义 GPU 的放置关系，每个 worker 都独立接入交换网络。用下面的坐标决定 worker r 接到哪个外部 Leaf。

```text
serverId = r / config.gpusPerServer
gpuIndex = r % config.gpusPerServer
```

其中`r` 是每个 worker 唯一的全局 rank，`gpuIndex` 是它在本服务器内的位置。不同服务器的 GPU 可以有相同的 `gpuIndex`，rail 模式将这些 GPU 接到同一个 Leaf，全局 rank 各不相同。

| 场景 | `config.mode` | worker 接入的 Leaf | 示例中各 Leaf 的 worker | 消息路径 |
|---|---|---|---|---|
| 纯 Leaf–Spine 基线 | `AccessMode::ServerGrouped` | `serverId` | [0,1,2,3]、[4,5,6,7]、[8,9,10,11]、[12,13,14,15] | 所有跨 worker 消息走外部 UDP |
| 机内互连 + rail | `AccessMode::RailOptimized` | `gpuIndex` | [0,4,8,12]、[1,5,9,13]、[2,6,10,14]、[3,7,11,15] | 同机走框架提供的机内互连，跨机走外部 UDP |

外部网络中，每个 worker 有一条接入链路。每个 Leaf 都连接全部 Spine，即使它下面没有接入 worker。这个 16-worker 示例的外部网络共有 22 个节点、24 条链路和 48 个链路端设备。一个包到同一 Leaf 下的另一 worker 经过两条链路，跨 Leaf 经过四条。

在这个示例中，rank 0 到 rank 4 是跨服务器通信，在纯 Leaf–Spine 基线中经过 Spine，在 rail 场景中只经过同一个 Leaf。rank 0 到 rank 1 是同机通信，在基线中经过同一个 Leaf，在 rail 场景中经过机内交换节点。

**连接、地址和参数**

1. 给三组节点安装包含 IPv4 的 InternetStack，并使用 IPv4 全局路由。每个节点的设备由协议栈创建的 loopback 和下述外部链路组成，设备编号可以随安装顺序变化，连线关系由设备所属的节点决定。
2. 为每个 worker r 建立到指定 Leaf 的独立 PointToPoint 链路。
3. 接入链路使用 `config.bandwidth`、`config.delay`。每条链路的子网是 `10.1.r.0/24`，worker 端用 `10.1.r.1`，Leaf 端用 `10.1.r.2`。
4. 为每个 Leaf `l` 和 Spine `s` 建立一条 PointToPoint 链路，使用 `config.fabricBandwidth`、`config.fabricDelay`。子网为 `10.2.k.0/24`，其中 `k = l * config.spines + s`。Leaf 端用 `10.2.k.1`，Spine 端用 `10.2.k.2`。
5. 每条外部链路的两个端设备都使用 MTU 1500 和容量为 `65536p` 的 `DropTailQueue<Packet>`。每个链路接口的首个 IPv4 地址使用上述地址和 `/24` 掩码。
6. 分完地址后，用 `Ipv4GlobalRoutingHelper::PopulateRoutingTables()` 生成路由表。同 Leaf 的两个 worker 通过该 Leaf 互通，跨 Leaf 时经过一台 Spine。运行逐包模拟时，框架会在 Leaf 上开启五元组 ECMP。报文可以经由任意一台等价的 Spine 转发。

**返回值** `Layout`。`addresses[r]` 是 rank `r` 的外部 IPv4 地址。`devices` 收集每条外部链路的两个端设备，各放一次，顺序不限。设备总数应为 `2 * (config.workers + config.leaves * config.spines)`。

默认每条 worker–Leaf 链路为 400 Gbps、5 µs，每条 Leaf–Spine 链路为 800 Gbps、2 µs。带宽取值参考了训练网络中的 400 Gbps GPU 接入和 800 Gbps 交换机端口。搭建拓扑时请使用 `config` 传入的带宽和时延。 [NVIDIA HGX 参考架构](https://docs.nvidia.com/enterprise-reference-architectures/hgx-ai-factory/latest/network-logical-architecture.html) · [Juniper QFX5240 交换机规格](https://www.juniper.net/documentation/us/en/hardware/qfx5240/topics/topic-map/qfx5240-system-overview.html)

**网络配置范围** 框架在创建网络时校验节点数量和接入条件。worker 数为 1 到 32，Leaf 数为 1 到 16，Spine 数为 1 到 8。`gpusPerServer` 取 1、2、4 或 8，且整除 `workers`，因此每台逻辑服务器的 GPU 数相同。纯 Leaf–Spine 基线满足 `workers / gpusPerServer <= leaves`，rail 场景满足 `gpusPerServer <= leaves`。外部链路的带宽和传播时延均为正。

参考 API：`PointToPointHelper`、`Ipv4AddressHelper`、`NodeContainer`。

### Exercise 3：让消息流动起来，并观察发送过程

在本练习中，我们先打开 Socket，再连接消息 Trace，最后处理一条大消息的分包和收齐。

每个场景的累计有效载荷不超过 16 MiB，单条消息最多为 1 MiB。各练习的输入保证尺寸和时间计算在对应类型可表示的范围内。

一条消息可以拆成多个报文。比如每包最多装 1024 字节时，2053 字节需要发三个包。接收方收齐全部报文后，消息才算完成。一次通信有多条消息时，框架等每条消息都完成后才推进依赖。零字节消息和发给自己的消息由框架直接在本地完成。消息 Trace 记录入队与收齐的时刻。

#### UDP Socket 初始化

实现 `OpenSocket(node, port, receive)`。

**参数** `node` 是已安装 InternetStack 的 worker。`port` 是要绑定的本地 UDP 端口，保证非零且尚未占用。`receive` 是有数据可读时要调用的 `Callback<void, Ptr<Socket>>`，也可能为空。

**实现步骤** 用 `Socket::CreateSocket()` 和 `UdpSocketFactory::GetTypeId()` 在 `node` 上创建 IPv4 UDP 端点。把 `RcvBufSize` 设为 16 MiB（`16 * 1024 * 1024` 字节），绑定 `InetSocketAddress(Ipv4Address::GetAny(), port)`，并用 `SetRecvCallback()` 安装传入的回调。

**返回值** 已绑定、可用的 `Ptr<Socket>`。调用方会负责管理 Socket 的关闭和后续收包。

#### 通过 Trace 统计消息 FCT 和有效吞吐率

本项以一次 `Transfer` 为一条逻辑消息，例如一个梯度分片、activation 或 KV 块。一条消息可以由多个报文组成。两个 Trace 都以消息为单位，在机内和外部路径上使用同样的计时口径。实际发送、收包和事件触发仍由框架负责。

**连接两个 TraceSource**

实现 `AttachMessageTrace(source, start, complete)`。

**参数** `source` 是框架提供的 `Ptr<MessageTrace>`。`start` 和 `complete` 都是 `Callback<void, uint64_t, Transfer>`，分别接收消息入队和收齐的通知，参数依次为消息 ID 和 `Transfer`。

**实现步骤** 在传入的 `source` 上用 `TraceConnectWithoutContext()` 把 `start` 接到 `MessageStart`，把 `complete` 接到 `MessageComplete`。每个 source 只调用一次连接方法，不同 source 使用各自传入的回调。

**返回值** 两次连接都成功时返回 `true`，否则返回 `false`。

- `MessageStart(id, message)`：非空、跨 worker 的消息提交给发送队列时触发。
- `MessageComplete(id, message)`：接收方收齐该消息全部有效载荷时触发。
- 两个事件都不直接携带时间，需要在回调中读取 `Simulator::Now()`。
- ID 在一个网络实例中唯一；不同实例可以使用相同 ID，每条消息恰好开始一次、完成一次。
- 以上这两个时间对应的函数在框架中都已经实现，不需要你再单独实现，你只需要完成连接 trace 操作即可。

**关联事件并计算指标**

实现 `RecordMessage(stats, id, message, complete)`。

**参数** `stats` 是本次统计要更新的 `MessageStats`。`id` 是该统计实例内的消息 ID，`message` 是原始 `Transfer`，其中 `message.bytes` 是整条消息的有效载荷字节数。`complete` 为 `false` 时表示入队，为 `true` 时表示收齐。

**实现步骤**

1. 开始时，在 `stats.pending[id]` 中保存当前仿真时间，不增加完成数或完成字节数。
2. 完成时，取出该 ID 的开始时间，以当前仿真时间作为完成时间，计算下列指标。
3. 按完成通知顺序向 `stats.samples` 追加一个 `MessageSample`，保留 ID、完整 `Transfer`、
   `start`、`finish`、`fct` 和 `goodputBps`。
4. 将 `stats.messages` 加 1，向 `stats.bytes` 累加 `message.bytes`，并删除该 ID 的 pending 项。

**返回值** `void`，结果写入传入的 `stats`。

```text
FCT = finish - start
消息有效吞吐率 goodputBps = message.bytes * 8.0 / FCT秒数
```

`fct` 保留 ns-3 的 `Time` 精度。使用 `Time::GetSeconds()` 得到秒数，再做浮点除法；不要先把时间截断成整数微秒。goodputBps 的单位为 bit/s，若为了显示而换成 Mbps，则需要再除以 1000000。

FCT 从消息进入发送队列时开始计时，到接收方收齐全部有效载荷为止。消息在发送端的等待、网络中的排队、发送和传播都计入这段时间。

**并发、边界和统计口径**

- 计数要使用传入的 `MessageStats`，不要把开始时间或计数保存在共享全局变量中。完成顺序可以不同于开始顺序，也可能同时开始或同时完成；需要保留其他尚未完成的 pending 项。
- `MessageStats` 默认 pending 和 samples 为空、计数为 0；计数和字节数只包含已完成消息。
- 框架排除零字节及自发自收消息，它们不触发这两个 Trace，也不占用统计 ID。`RecordMessage()` 的合法输入保证字节数为正、源与目的不同、完成时间严格晚于开始时间。
- 开始和完成事件携带相同的 ID 与 `Transfer`，允许不同实例的 ID 重复。不要求处理重复事件、缺失开始事件、丢包超时或其他非法输入。
- `message.bytes` 只统计一次有效载荷，不包含实验头、UDP/IP、链路头。
- 这里计算的是**每条消息**的有效吞吐率。不能用“总字节数 / 所有 FCT 之和”来计算并发场景的整体吞吐率。

`start`、`finish` 和 `fct` 保留 `Time` 精度。`goodputBps` 的允许误差为 `max(1e-6, expectedGoodput * 1e-9)` bit/s。
FCT、并发消息和 goodput 的说明与计算示例见背景材料第 10 节「消息完成时间与有效吞吐率」。

#### 消息分包

实现 `Packetize(bytes, maxPayload)`。

**参数** `bytes` 是整条消息的有效载荷字节数，可以为 0。`maxPayload` 是单包的有效载荷上限，取 1 到 1024 字节。逐包模拟时，`UdpNetwork` 传入的上限是 1024 字节。

**实现步骤** 从消息开头依次分配大小为 `maxPayload` 的满包。如果还有余数，把余数作为最后一个包的大小。

**返回值** 按发送顺序排列的 `std::vector<uint32_t>`，每项是一个包的有效载荷字节数，范围为 1 到 `maxPayload`。各项相加应等于 `bytes`，整除时只有满包，零字节消息返回空向量。

```text
Packetize(2053,1024) = [1024,1024,5]
Packetize(2048,1024) = [1024,1024]
Packetize(0,1024)    = []
```

框架检查每项的大小和列表的总字节数。随后按列表顺序创建 `Packet`，为每个包加上 16 字节的实验头，并通过定时事件逐个发送。

#### 接收进度与一次完成

实现 `Receive(state, chunk, bytes, expected)`。

**参数** `state` 是当前这条消息的 `ReceiveState`，首次接收前 `seen` 为空、`bytes` 为 0、`complete` 为 `false`。`chunk` 是同一消息内从 0 开始的报文序号，`bytes` 是当前包的有效载荷字节数，`expected` 是整条消息应收的有效载荷字节数。

**实现步骤**

```text
如果 state.complete 已为 true，返回 false
如果 state.seen 已包含 chunk，返回 false
将 chunk 加入 state.seen，并给 state.bytes 加上 bytes
如果 state.bytes 等于 expected，将 state.complete 设为 true，并返回 true
否则返回 false
```

**返回值** 只有本次调用让消息从未完成变为收齐时才返回 `true`。未收齐、重复包和完成后的调用均返回 `false`，其中重复包和完成后的调用应保留原有状态。

报文可能乱序到达或重复到达。每条消息使用独立的 `state`。

#### 框架怎样发送报文

机内通信和机间通信共用分包与接收进度接口。每个报文最多携带 1024 字节有效载荷和 16 字节实验头，这个大小可避免外部 UDP 报文发生 IP 分片。每个 worker 的机内和外部接口分别使用一个 FIFO，机内设备按自身带宽发送。

外部网络的发包间隔等于完整报文在接入链路上的串行化时间乘以 `externalPacingFactor`。计算报文大小时，除了有效载荷，还计入 16 字节的实验头、8 字节的 UDP 头、20 字节的 IPv4 头和 2 字节的点到点 PPP 头。

框架默认把 `externalPacingFactor` 设为 `2`，给多个 worker 的流量汇聚到同一条链路时留出余量。设为 `1` 时，发送器按接入链路的串行化时间提交下一包。这是 Lab 对发包节奏的简化设置，报文在网络中的排队和传输仍由 ns-3 模拟。在默认的 32 worker、400 Gbps 场景中，单个报文的串行化时间只有几十纳秒，消息 FCT 主要由链路传播时延和任务依赖决定，因此把 factor 从 `2` 改成 `1` 对 `finish_us` 的影响很小；它主要在大量 worker 汇聚到同一条接入链路、排队明显时体现。

### Exercise 4：用 Ring 实现 collective 的发送计划

在 DP 和 TP 中，多张 GPU 往往需要汇总各自的部分结果。AllReduce 的概念是让所有 rank 得到同一份规约结果。本 Lab 用 Ring ReduceScatter 和 Ring AllGather 两阶段模拟它的通信。通信原语的输入与输出见背景材料第 3 节，下面给出本题要求的发送计划。

两个方法共用同一个环。沿 `group` 的组内位置找到下一个成员，再用 `group` 查出它的全局 rank。最后一个成员发给第一个成员。`bytes` 表示完整张量的有效载荷字节数，可能为 0，也可能无法被组大小整除。用 `Split(bytes, group.size())` 得到各分片的大小，余数优先分给靠前的分片，例如 `Split(10, 3)` 得到 `[4, 3, 3]`。分片编号与组内位置一一对应，均从 0 开始。

设 `n = group.size()`，每个阶段各有 `n - 1` 轮，且各自从第 0 轮开始。框架只会用 `0 <= step < n - 1` 调用这两个方法。单成员集合通信没有发送轮次，任务图中仍保留题面要求的集合通信任务。

**返回值** 两个方法都返回当前轮的 `Round`。每个成员各发一条消息，字节数取所发分片的大小，`Transfer.chunk` 填该分片的编号。保留零字节消息，返回顺序不限。`Executor` 负责发送消息，并在本轮全部交付后推进到下一轮。

#### Ring ReduceScatter

实现 `ReduceScatter(group, bytes, step)`。

**参数** `group` 是按环顺序排列的全局 rank 列表，`bytes` 是完整张量的有效载荷字节数，`step` 是 ReduceScatter 阶段的轮次。

**每轮发送什么** 第 0 轮，每个成员发送与自己组内位置对应的分片。之后每轮发送上一轮从前一个成员收到的分片。最后一轮收尾时，每个成员保留的是与环上下一位成员对应的分片。

#### Ring AllGather

实现 `AllGather(group, bytes, step)`。

**参数** `group` 和 `bytes` 与 `ReduceScatter()` 相同，`step` 是 AllGather 阶段自己的轮次。

**每轮发送什么** 第 0 轮，每个成员发送它在 ReduceScatter 结束时保留的分片。之后每轮发送上一轮从前一个成员收到的分片。

### 任务标签与图结构约定

调用 `graph.Compute()`、`graph.Send()`、`graph.Collective()` 或 `graph.Exchange()` 时，最后一个参数是任务的 `label`。框架的检查工具会按标签定位任务。请按下表生成标签，保留固定前缀和分隔用的 `.`，将 `<...>` 替换成实际数字。

| 策略 | 标签格式 | 数字怎么填 | 每次调用的任务数 |
| --- | --- | --- | ---: |
| 数据并行 | `dp.compute.<iteration>.<rank>`、`dp.sync.<iteration>` | `iteration` 是本次调用中的迭代编号，`rank` 是 worker 的全局编号。 | `iterations * (P + 1)` |
| 张量并行 | `tp.compute.<layer>.<rank>`、`tp.sync.<layer>` | `layer` 是本次调用中的层编号，`rank` 是 worker 的全局编号。 | `layers * (P + 1)` |
| 流水线并行 | `pp.f.<m>.<s>`、`pp.f.send.<m>.<s>`、`pp.b.<m>.<s>`、`pp.b.send.<m>.<s>` | `f` 和 `b` 分别表示前向和反向。`m` 是 microbatch 编号，`s` 是计算所在的 stage。发送任务填发送方的 stage 下标。 | `2 * M * S + 2 * M * (S - 1)` |
| 专家并行 | `ep.dispatch`、`ep.compute.<j>`、`ep.combine` | `j` 是专家所在 worker 在 `group` 中的下标，对应 token 矩阵的第 `j` 列。分发和返回任务使用固定标签。 | `P + 2` |
| 上下文并行 | `cp.attn.<step>.<i>`、`cp.kv.<step>.<i>` | `step` 是 Ring-KV 的轮次，`i` 是执行 attention 或发出 KV 的 worker 在 `group` 中的下标。 | `P * P + P * (P - 1)` |

`P` 是 group 的成员数，`M` 是 microbatch 数量，`S` 是 stage 数量。 iteration 、 layer 、 microbatch 、 stage 、组内位置和 step 均从 0 编号。每次调用生成的任务数量应与上表一致。

标签中的 `sync`标记组内所有 worker 完成本地计算后执行的 `Kind::AllReduce` 任务。数据并行用它同步本轮梯度，张量并行用它汇总本层计算结果。

例如，数据并行的第一个 iteration 中，rank 7 的计算任务标签是 `dp.compute.0.7`，组内梯度同步任务的标签是 `dp.sync.0`。构造计算任务时，可以用 `std::to_string()` 拼接标签。

```cpp
auto label = "dp.compute." + std::to_string(iteration) + "." + std::to_string(rank);
auto taskId = graph.Compute(rank, compute, deps, label);
```

若 `group = [7, 2, 9]`，rank 2 的专家计算标签是 `ep.compute.1`。上下文并行在 `step = 1` 时，rank 2 发出的 KV 消息任务标签是 `cp.kv.1.1`。标签末尾的 `1` 来自发送方的组内位置，消息的 `Transfer.chunk` 则记录当前 KV 块最初所属的位置。

构图方法接收的 `graph` 可能已有任务。将新任务追加到图的末尾，保留已有任务及其 `TaskId`。`deps` 可以为空，其中的 ID 指向同一张图里已加入的任务。题面要求的先后关系可以直接写进 `deps`，也可以通过其他任务间接建立。互不依赖的任务可以按任意顺序加入图中。

每次调用都按本次的参数构图。同一个 `Policy` 可以被多次调用，也可以用于不同的图，临时的任务 ID、分组和依赖列表在每次调用内管理。标签可以在不同调用中重复使用，`Executor` 和 `deps` 用同一张图内唯一的 `TaskId` 引用任务。各构图方法的返回值给出相应的完成任务 ID，可用作下一阶段的依赖。

### Exercise 5：构造 DP、TP 和 PP 的任务图

之前的练习处理“网络内部如何传数据”，下面我们开始处理“训练何时需要传数据”。DP 和 TP 都使用本地计算后同步的模板，但同步对象不同；PP 则让不同 stage 交换 activation 和反向梯度。如果你还不太清楚这些术语，先读背景材料第 4～6 节，再回来对照接口参数。

以下这几个方法负责构造任务图。用 `deps` 表达任务的先后关系，并按前面的「任务标签与图结构约定」填写 `label`。

#### 数据并行 DP

实现 `Dp(graph, group, iterations, compute, gradient, deps)`，构造简化的分布式数据并行（Distributed Data Parallel，DDP）任务图。

**参数** `graph` 是要追加任务的图，`group` 是参与同步的有序 rank 列表，`iterations` 是要追加的迭代数，至少为 1。`compute` 是每个 worker 每次迭代的基础计算时长，`gradient` 是每次 AllReduce 的完整梯度字节数，`deps` 是进入第一轮前需要完成的任务。

**实现步骤** 每轮为 `group` 中的每个 rank 添加一个时长为 `compute` 的计算任务。第一轮的计算都等待 `deps`，后续轮的计算都等待上一轮同步。每轮添加一个 `Kind::AllReduce` 任务，沿用输入的 group 顺序，设置 `bytes = gradient`，并等待本轮全部计算完成。单成员 group 和零字节梯度也保留同步任务。

**返回值** 最后一轮 AllReduce 任务的 `TaskId`。

#### 张量并行 TP

实现 `Tp(graph, group, layers, compute, activation, deps)`，构造题面指定的张量并行层模板。

**参数** `graph` 是要追加任务的图，`group` 是参与层内同步的有序 rank 列表，`layers` 是层数，至少为 1。`compute` 是单个 worker 执行一层分片计算的基础时长，直接用作任务时长。`activation` 是每层需规约的完整张量字节数，`deps` 是进入第一层前需要完成的任务。

**实现步骤** 每层为每个 rank 添加一个计算任务。第一层的计算都等待 `deps`，后续层的计算都等待上一层同步。每层添加一个 `Kind::AllReduce` 任务，沿用输入的 group 顺序，设置 `bytes = activation`，并等待本层全部计算完成。单成员 group 和零字节 activation 也保留同步任务。

**返回值** 最后一层 AllReduce 任务的 `TaskId`。

#### 流水线并行 PP

实现 `Pp(graph, stages, microbatches, compute, activation, deps)`。

**参数** `graph` 是要追加任务的图。`stages` 按前向顺序列出各 stage 的 worker rank，`stages[s]` 是第 `s` 个 stage 的 rank。`microbatches` 是 microbatch 数，至少为 1。`compute` 是一次前向或反向计算的基础时长，`activation` 是单条跨 stage 消息的有效载荷字节数，两个方向都用这两个值。`deps` 是整个流水线开始前需要完成的任务。

**实现步骤** 按 GPipe 的顺序添加任务。设 `M = microbatches`、`S = stages.size()`。

```text
for m = 0 .. M-1:
    for s = 0 .. S-1:
        添加前向计算 F(m,s)
        若 s < S-1，添加向 stage s+1 的 activation 传输

全部前向计算完成后：
for m = M-1 .. 0:
    for s = S-1 .. 0:
        添加反向计算 B(m,s)
        若 s > 0，添加向 stage s-1 的 gradient 传输
```

构图时用 `deps` 表达以下等待关系。

- 所有前向计算都要直接或间接等待传入的初始 `deps`。当 `m > 0` 时，`F(m, s)` 等待 `F(m - 1, s)`。当 `s > 0` 时，还要等待同一个 microbatch 从上一 stage 发来的前向消息收齐。
- 所有反向计算都要等待全部前向计算。可以用每个 microbatch 在最后一个 stage 的前向计算作为屏障。当 `m + 1 < M` 时，`B(m, s)` 等待 `B(m + 1, s)`。当 `s + 1 < S` 时，还要等待同一个 microbatch 从下一 stage 发来的反向消息收齐。
- 发送任务依赖产生对应数据的计算，接收方计算依赖该发送任务完成。
- 每条边界消息都用完整的 `activation` 字节。`Transfer.chunk` 可填 0。同一 stage 的计算可以和上一条消息的发送重叠。
- 单 stage 时仍需构造全部前向和反向计算，保留阶段间的屏障。

**返回值** `Deps`，包含每个 microbatch 在 stage 0 的反向计算 `TaskId`，每个恰好一次，共 `M` 个，顺序不限。

### Exercise 6：模拟 MoE 的专家并行

接下来看专家并行。MoE 层会把 token 交给不同 expert，各条消息也就不一定一样大。例如 GPU0 有三个 token 要交给 GPU1，而 GPU1 只有一个 token 要交给 GPU0，两个方向的字节数就不同。我们会用一个矩阵记录这些数量，再用 AllToAllV 把 token 分发出去，并把结果送回来。

先完成 `AllToAll()`，再完成 `Ep()`。前者的矩阵按字节计量，后者按 token 计数。两个矩阵的行数和列数都等于 `group.size()`，行列下标都是组内位置，通过 `group[i]` 或 `group[j]` 查出对应的全局 rank。

#### AllToAllV 每轮发送计划

实现 `AllToAll(group, bytes, step)`。

**参数** `group` 是有序的全局 rank 列表。`bytes` 是字节数矩阵，`bytes[i][j]` 是从 `group[i]` 发往 `group[j]` 的有效载荷字节数。`step` 是 AllToAllV 的轮次，从 0 到 `group.size() - 2`。

**每轮发送什么** 第 0 轮，每个成员发给 `group` 中的下一位。每过一轮，目的位置再向前移一位，到列表末尾就绕回开头。每条消息的字节数从矩阵中读取。对角项代表留在本地的数据，只在构建专家并行任务图时使用。

**返回值** 当前轮的 `Round`，每个成员各发一条消息。`Transfer.chunk` 统一填 `0`，保留零字节消息，返回顺序不限。

#### 专家并行 EP

真实模型先由 router 为各 token 选择 expert，再按来源和目的 worker 汇总 token 数。本 Lab 直接把这一步的统计结果作为 `tokens` 参数传入，不要求运行 router 或根据文本选择 expert。不同用例会提供不同矩阵，按传入值构图即可，不需要你自行随机分配或套用固定矩阵。MoE、路由矩阵的来源，可以参考背景材料第 7 节。

实现 `Ep(graph, group, tokens, tokenBytes, perToken, deps)`。一个 worker 对应一个聚合 expert。

**参数** `graph` 是要追加任务的图，`group` 是专家所在 worker 的有序 rank 列表。`tokens` 是 token 数量矩阵，`tokens[i][j]` 是 `group[i]` 路由给 `group[j]` 的 token 数，包含本地对角项。`tokenBytes` 是每个 token 的有效载荷字节数，`perToken` 是处理一个 token 的基础计算时长。`deps` 是开始分发前需要完成的任务。

**实现步骤**

1. 计算 `dispatch[i][j] = tokens[i][j] * tokenBytes`，包括对角项。用 `graph.Exchange()` 添加分发任务，传入原有的 `group` 顺序和初始 `deps`。
2. 分发完成后，为每个 `group[j]` 添加一次专家计算。基础时长为 `perToken * sum(tokens[i][j])`，对所有源位置 `i` 求和。零 token 的专家也添加零耗时计算任务。
3. 所有专家计算完成后，用 `graph.Exchange()` 添加 combine 任务。沿用相同的 `group`，用 `combine[j][i] = dispatch[i][j]` 把结果发回原 worker。

**返回值** combine 任务的 `TaskId`。

### Exercise 7：模拟长序列的上下文并行

DP 让 GPU 处理不同样本，CP 则让 GPU 处理同一个样本的不同序列块。每个 rank 保留自己的 Q，但要依次获得其他块的 KV，才能完成本题规定的 attention 访问。如果你对 Q/K/V 还没有印象，可以先读背景材料第 8 节。

这个练习与 collective 的 Ring 计划有些相似，但它还包含每轮本地计算。我们可以先沿着一个 rank 跟踪 KV 的流动：它第一次发送自己的块，之后发送的就是从邻居收到的块。因此，每一轮都要记住当前块原来属于谁。下面我们已经给出了伪代码，接下来你只需要把其中的计算、发送和等待关系写成任务图即可。

实现 `Cp(graph, group, kvBytes, compute, deps)`，构造一个前向 Ring-KV attention 块。同一条序列被切到 `P` 个 CP rank，每个 rank 保留本地 Q，依次处理各位置的 K/V。CP group 独立于 TP group。

**参数** `graph` 是要追加任务的图，`group` 是按环顺序排列的 CP rank 列表，`P = group.size()`。`kvBytes` 是完整序列的 **K 和 V 合计字节数**，对应当前 TP 分片，可以直接按 `P` 切分。`compute` 是一对非空本地 Q 块与非空 KV 块的基础计算时长。`deps` 是第 0 轮所有 attention 计算要等待的任务。

**实现步骤** 先用 `Split(kvBytes, P)` 得到各原始块的大小。零字节的原始块表示该位置没有本地 token。本地 Q 为空或本轮 KV 块为空时，对应的计算任务时长填 0。按下面的依赖追加计算和发送任务。

```text
ready[i] = 初始 deps
for step = 0 .. P - 1:
    对所有位置 i：
        owner = (i + P - step) % P
        添加 attention 计算 A(step, i)，依赖 ready[i]
        计算使用本地 Q 和原始 owner 的 KV 块
    如果 step < P - 1：
        对所有位置 i：
            将当前 KV 块发送给位置 (i + 1) % P，发送依赖 A(step, i)
        对所有位置 i：
            ready[i] = {本轮本地计算, 本轮来自前一个位置的发送}
```

转发时使用当前 KV 块的字节数，并用 `Transfer.chunk` 记录这个块最初所属的组内位置 `owner`。例如 `P = 3` 时，位置 0 的 attention 依次处理原本属于位置 0、2、1 的 KV 块。其中来自位置 2 的块会由位置 0 转发给位置 1。

每轮我们都会为每个位置添加计算任务，前 `P - 1` 轮还要为每个位置添加发送任务。即使 Q 为空，也要转发当前 KV。零字节的发送任务由框架直接完成，单 rank 只有本地计算。

**返回值** `Deps`，包含每个 rank 在最后一轮的 attention 计算 `TaskId`，每个恰好一次，共 `P` 个，顺序不限。

每个 rank 的计算按轮次串行，下一轮同时等待本地前一轮计算和对应 KV 到达。不要求额外的全组屏障或计算/通信流水优化。本任务使用完整 attention 的简化访问模式，不模拟 causal mask 的三角裁剪、数值 softmax 合并、反向 dKV 规约或 FlashAttention 内核。保留的是实际 CP 的序列分片、跨块 KV 通信和因果依赖。

### Exercise 8：把 GPU 组织成并行通信组

同一张 GPU 可以参加多种通信。例如四张 GPU 中，`[0, 1]`、`[2, 3]` 可以分别合作计算两个矩阵分片组，而 `[0, 2]`、`[1, 3]` 又分别交换两个序列块。分组决定逻辑协作关系，接到哪个 Leaf 则决定物理路径。

前面的并行方法都接收现成 group；在本练习中，你需要根据坐标把它们生成出来。不必建立一个额外的第五维设备数组：本题的 EP 在 data 轴内划小组，设备总数仍为 `D * P * C * T`。这部分的具体示意图见背景材料第 9 节。

实现 `Groups(mesh)`。

**参数** `mesh` 给出五种并行度。`D = mesh.data`、`P = mesh.pipeline`、`C = mesh.context`、`T = mesh.tensor`，`E = mesh.expert`。这五个值都是正整数，`E` 整除 `D`，且 `D * P * C * T` 不超过 32。坐标 `d`、`p`、`c`、`t` 从 0 开始，各自的上限为并行度减一。`E` 指定数据维度内每个专家组的大小。

`Groups()` 只生成成员列表，单个输出组可以包含 32 个 rank。例如 `D = 16`、`P = 1`、`C = 2`、`T = 1`、`E = 2` 时，唯一的梯度组包含 rank 0 到 31。这个组可以直接作为 `Dp()` 等构图方法的 `group` 参数；任务图最多使用 32 个 rank。

**实现步骤** 用 `Mesh::Rank(d, p, c, t)` 将坐标转换为全局 rank。

```text
rank = ((d * P + p) * C + c) * T + t
```

对每组固定坐标，按表中的顺序遍历变化坐标。只有一个成员的组也要生成。

| 返回字段 | 固定坐标 | 变化坐标 | 组数 | 每组成员数 |
|---|---|---|---:|---:|
| tensor | d,p,c | t 从小到大 | D\*P\*C | T |
| context | d,p,t | c 从小到大 | D\*P\*T | C |
| pipeline | d,c,t | p 从小到大 | D\*C\*T | P |
| expert | p,c,t 和 d 所属的小组 | d 从 base 到 base + E - 1，base = 0, E, 2E,... | P\*C\*T \* (D / E) | E |
| gradient | p,t | d 为外层、c 为内层，均从小到大 | P \* T | D \* C |

**返回值** 填满上述五个字段的 `ParallelGroups`。每个字段的外层向量内，各组顺序不限。每组内部必须按表中的坐标顺序排列 rank，各字段内的分组都应完整且无重复。

例如 `D = 1`、`P = 1`、`C = 2`、`T = 2`、`E = 1` 时，TP 组是 `[0, 1]`、`[2, 3]`。CP 组和 dense 梯度组都是 `[0, 2]`、`[1, 3]`。EP 生成四个单成员组，PP 生成四条单成员 lane。

EP 使用 `d` 轴内的小组，dense 参数梯度沿 `d` 和 `c` 两轴同步，背景材料解释了原因。按传入的并行度生成分组，混合场景会使用这些分组构图并运行逐包模拟。

### Exercise 9：运行混合场景，检查各部分能否一起工作

前面的练习分别检查了每个组件。现在运行 `llm-5p-demo`，用已完成的方法跑一次预设的 32 worker 混合训练场景，检查计算和通信能否按任务依赖全部完成。用 `llm-5p-tests` 查看检查点的通过情况。

在 `demo.cc` 中，`CommandLine::AddValue()` 将命令行参数绑定到变量，`Parse()` 读取它们。`--fixed=1` 选择固定延迟后端：不创建 `UdpNetwork`，每条通信任务统一按 `7 us` 完成，因此 `finish_us` 只反映任务图依赖，不代表网络性能。默认使用纯 Leaf–Spine 基线做逐包模拟，`--topology=rail` 选择机内互连 + rail 场景。逐包模式下可以用 `--externalPacingFactor=1` 试运行线速提交。

在 rail 场景中，每台逻辑服务器的 GPU 通过独立链路连接框架安装的机内交换节点。每条机内链路的示例参数是 1.6 Tbps 带宽和 200 ns 传播时延，用来近似带宽更高、时延更低的机内路径。同机报文经交换节点逐包交付，接收方收齐整条消息后才解锁后续任务。两种场景的完成时间差异同时包含机内分流与外部接入的影响。

可以按下面的顺序试跑混合训练场景。

```bash
./ns3 run 'llm-5p-demo --fixed=1'
./ns3 run llm-5p-demo
./ns3 run 'llm-5p-demo --topology=rail'
```

先运行固定后端，可以暂时把网络细节放在一边，集中检查任务图和依赖。这部分通过后，再运行逐包模拟。如果这时出现问题，就从外部拓扑、分包、接收和 collective 计划逐步排查，如果只是统计不符，再检查两个 Trace 是否连对，以及消息 ID 是否匹配。

仿真完成后，程序会输出一行结果。各字段的含义见下表。

| 字段 | 如何理解 |
|---|---|
| `tasks` | 任务图中的任务数。默认 M=2 时为 436。 |
| `complete` | 所有任务是否完成，应为 1 |
| `finish_us` | 图中最后一个任务完成时的仿真时间；固定后端下每条通信固定 7 us，因此只用于检查依赖 |
| `sent` / `received` | 机内和外部两条路径的有效载荷合计，默认均为 549464 字节。 |
| `intra_sent` / `intra_received` | 经过机内互连的有效载荷。默认规模下，基线为 0，rail 场景均为 393572 字节。 |
| `drops` | 框架观察到的丢包数，应为 0 |
| `messages` | 经网络传输并完成的逻辑消息数 |
| `mean_fct_us` | 完成消息的平均 FCT，以微秒显示 |

固定后端没有真实网络，因此不会输出网络字节数、丢包数或消息指标。

#### 混合场景的组成

混合场景模板 `BuildHybrid()` 使用 32 个 worker，配置为 DP = 4、PP = 2、CP = 2、TP = 2、EP = 2。两种接入模式都运行同一张任务图，并使用 4 台逻辑服务器，每台 8 个 GPU。纯 Leaf–Spine 基线有 4 个 Leaf，rail 场景有 8 个 Leaf，两者均有 2 个 Spine。全局 rank 为 `((d * 2 + p) * 2 + c) * 2 + t`。`d` 取 0 到 3，`p`、`c`、`t` 各取 0 或 1。

| 通信组 | 固定的坐标 | 变化的坐标 | 组数与大小 |
|---|---|---|---|
| TP | d, p, c | t | 16 组，每组 2 rank |
| CP | d, p, t | c | 16 组，每组 2 rank |
| EP | p, c, t 以及 d 所在的分组 | d 在组内的取值 | 16 组，每组 2 rank |
| PP lane | d, c, t | p | 16 条，每条 2 stage |
| dense 梯度同步 | p, t | d, c | 4 组，每组 8 rank |

CP rank 的 dense 权重是副本，序列分片产生的梯度贡献也需要同步，因此 dense 梯度同步覆盖 DP 和 CP 两个坐标。这里通过现有 `Dp()` 接口对组内的 8 个 rank 执行同步。固定 `p`、`c`、`t` 后，专家并行将 `d` 划为 `[0, 1]` 和 `[2, 3]` 两组，设备总数仍为 32。这个模型只模拟专家并行的前向过程。你实现的 `Groups()` 会为这个场景生成 group，数据尺寸和执行流程已在模板中给出，无需另写混合调度器。

固定步骤按如下阶段组成：

1. 16 个 TP group 各执行一个 TP 层。
2. 16 个 CP group 等待相应两个序列块的 TP 完成，再执行 Ring-KV attention。
3. 所有 CP 块结束后，16 个 EP group 执行 MoE 前向通信块。
4. EP 全部结束后，16 条 PP lane 各执行一个 GPipe 流程。
5. 所有 PP lane 结束后，四个 DP×CP 梯度组执行一次计算与梯度同步。

每步有 `244 + 96 * M` 个任务，M 是 microbatch 数量。多次调用 `BuildHybrid()` 会串行连接各步。每步网络有效载荷总量为 `scale * (352792 + 98336 * M)` 字节。这是阶段式合成通信流程：五种策略共同运行，但没有完整 Transformer 层级嵌套、真实 MoE/CP 反向传播或专家梯度语义，不用于预测真实训练吞吐量。

## 三、提交评测

### 1. 提交什么？

请提交整个作业仓库，并保留 `scratch/llm-5p/solution.cc` 的路径、公开接口和 `MakePolicy()` 工厂入口。评测时，我们只从提交的仓库中提取这份源文件，放入评测环境提供的统一仓库副本重新编译，再用该环境的框架、测试和评分脚本运行。具体提交入口和截止时间以课程发布信息为准。

### 2. 本地验证

运行下发版本的全部公开测试，程序会按需编译修改后的代码。

```bash
./ns3 run llm-5p-tests
```

注意：`./test.py` 运行的是 ns-3 自带的测试套件，Lab 的检查点由 `llm-5p-tests` 运行；不要用 `./test.py` 判断作业是否完成。

下发包只包含 CP01–CP17；全部公开点通过时，末尾显示 `17/17 checkpoints passed`。只想验证刚完成的方法时，在下方的检查点表中找到编号，再用 `--gtest_filter` 选择。以分包方法为例。

```bash
./ns3 run 'llm-5p-tests --gtest_filter=CP06.*'
```

`CP06.*` 选中这个检查点的全部用例。多个筛选条件用英文冒号连接。只选中某个检查点的一部分用例时，程序会显示 `INCOMPLETE`。可以先用 `llm-5p-demo --fixed=1` 检查任务依赖，再跑一次逐包模拟，看看 UDP 收发和集合通信能否正常完成。

测试未通过时，`ns3 run` 会打印 `Command ... returned non-zero exit status 1`；这是测试程序的失败返回码，不是构建失败。

### 3. 22 个检查点

| 检查点 | 检查内容 | 可见性 |
|---|---|---|
| CP01 | 检查纯 Leaf–Spine 的连线、地址和链路参数，以及同 Leaf 和跨 Leaf 的转发路径、worker 两两之间的 UDP 可达性 | 公开 |
| CP02 | 检查按 rail 接入时 GPU 是否连到正确的 Leaf，以及跨服务器的同 rail 和跨 rail 转发路径、worker 两两之间的外部 UDP 可达性 | 公开 |
| CP03 | 检查 UDP Socket 是否正确绑定、设置接收缓冲区，以及有数据到达时是否调用已注册的回调 | 公开 |
| CP04 | 检查消息开始和完成事件是否分别触发正确的回调，以及两个 `MessageTrace` 对象的通知是否独立 | 公开 |
| CP05 | 多条消息交错开始和完成时，检查是否按 ID 配对，是否正确记录每条消息的 FCT 和有效吞吐率，以及累计完成数和字节数 | 公开 |
| CP06 | 检查满包和尾包的大小、零字节消息、最小单包载荷上限和最大消息 | 公开 |
| CP07 | 检查乱序包的接收进度、重复包是否保留原有状态，以及每条消息是否在收齐时只通知一次 | 公开 |
| CP08 | 检查 Ring ReduceScatter 每轮的发送方、接收方、分片编号和字节数 | 公开 |
| CP09 | 以 ReduceScatter 结束时的分片分布为起点，检查 Ring AllGather 每轮发给谁、发送哪个分片和多少字节 | 公开 |
| CP10 | 检查数据并行每次 iteration 是否等组内计算全部完成再同步梯度，以及下一次 iteration 是否等待同步结束 | 公开 |
| CP11 | 检查张量并行层内的 AllReduce 是否等各 worker 算完，以及下一层是否等待本层结果汇总完成 | 公开 |
| CP12 | 检查流水线各 stage 的前向 activation 和反向梯度传输，以及不同 microbatch 的计算顺序和前后向依赖 | 公开 |
| CP13 | 根据字节数矩阵，检查 AllToAllV 每轮的收发 rank 和载荷大小，包括本轮应返回的零字节消息 | 公开 |
| CP14 | 按 token 分配矩阵检查专家并行的分发、专家计算和结果返回，并核对本地 token 是否计入计算量 | 公开 |
| CP15 | 检查上下文并行每轮转发的 KV 块，以及下一轮 attention 是否等到 KV 到达且本地前一轮计算完成 | 公开 |
| CP16 | 根据默认 `Mesh` 配置生成五类并行通信组，检查各组成员和组内顺序是否正确 | 公开 |
| CP17 | 检查部分边界情况处理、16 成员通信计划、32 rank 分组及两种 32 worker 拓扑 | 公开 |
| CP18 | 换一组参数搭建两种外部拓扑，检查连线、地址、链路参数和 worker 之间的 UDP 可达性 | 隐藏 |
| CP19 | 同时收发多条 UDP 消息并运行多个集合通信任务，检查消息能否收齐、收发统计是否准确 | 隐藏 |
| CP20 | 在两种拓扑上逐包运行由五种并行组成的多步训练，检查前后步骤的依赖和机内、机间收发量 | 隐藏 |
| CP21 | 为不同的 `Mesh` 生成通信组，检查每组包含哪些 rank，以及组内顺序是否正确 | 隐藏 |
| CP22 | 用同一个 `Policy` 按不同参数重复构图，并用固定通信延迟运行任务图，检查 worker 快慢不同时后续任务是否等齐前置任务 | 隐藏 |

评测以通过的检查点数量为准，每个检查点等权。**一个检查点内的所有用例都通过，该点才算通过。** 下发的测试程序包含 17 个公开检查点（CP01–CP17），完整评测另外运行 5 个隐藏检查点（CP18–CP22）。 

完整评测在独立进程中运行每个检查点，默认限制 30 秒实际运行时间。超时、崩溃、跳过用例或缺少对应测试都视为未通过，后续检查点继续运行。本地直接运行测试程序时，所有选中的测试在同一进程内执行，正常结束后统一输出通过的检查点数量。
