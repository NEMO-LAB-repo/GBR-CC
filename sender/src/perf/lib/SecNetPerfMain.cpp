/*++

    Copyright (c) Microsoft Corporation.
    Licensed under the MIT License.

Abstract:

    QUIC Perf Main execution engine.

--*/

#include "SecNetPerf.h"
#include "PerfServer.h"
#include "PerfClient.h"
#include "Tcp.h"

// 使用新的TCP日志器接口替换旧的
#include "tcp_logger.h"
#include "quic_log_path.h"
#include <errno.h>
#include <sys/stat.h>

// Cellular ratio receiver for BBR optimization
extern "C" {
#include "cellular_ratio.h"
}

// Creates the log directory and any missing parents.
static int CreateLogDirectory() {
    char Path[QUIC_LOG_PATH_MAX];
    int Length = snprintf(Path, sizeof(Path), "%s", QuicLogGetDir());
    if (Length <= 0 || (size_t)Length >= sizeof(Path)) {
        return -1;
    }
    for (char* p = Path + 1; *p != '\0'; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(Path, 0755) != 0 && errno != EEXIST) {
                return -1;
            }
            *p = '/';
        }
    }
    return (mkdir(Path, 0755) != 0 && errno != EEXIST) ? -1 : 0;
}

const MsQuicApi* MsQuic;
CXPLAT_WORKER_POOL* WorkerPool;
CXPLAT_DATAPATH* Datapath;
CxPlatWatchdog* Watchdog;
PerfServer* Server;
PerfClient* Client;
BOOLEAN UseTcp = FALSE;
BOOLEAN EnableTcpLogging = FALSE;
BOOLEAN EnableCellularRatio = FALSE;

uint32_t MaxRuntime = 0;
QUIC_EXECUTION_PROFILE PerfDefaultExecutionProfile = QUIC_EXECUTION_PROFILE_LOW_LATENCY;
TCP_EXECUTION_PROFILE TcpDefaultExecutionProfile = TCP_EXECUTION_PROFILE_LOW_LATENCY;
QUIC_CONGESTION_CONTROL_ALGORITHM PerfDefaultCongestionControl = QUIC_CONGESTION_CONTROL_ALGORITHM_CUBIC;
uint8_t PerfDefaultEcnEnabled = false;
uint8_t PerfDefaultQeoAllowed = false;
uint8_t PerfDefaultHighPriority = false;
uint8_t PerfDefaultAffinitizeThreads = false;

#ifdef _KERNEL_MODE
volatile int BufferCurrent;
char Buffer[BufferLength];
static inline LONG _strtol(const CHAR* nptr, CHAR** endptr, int base) {
    UNREFERENCED_PARAMETER(base);
    ULONG temp;
    RtlCharToInteger(nptr, base, &temp);
    if (endptr != NULL) {
        const CHAR* ptr = nptr;
        while (*ptr >= '0' && *ptr <= '9') {
            ptr++;
        }
        *endptr = (CHAR*)ptr;
    }
    return (LONG)temp;
}

static inline ULONG _strtoul(const CHAR* nptr, CHAR** endptr, int base) {
    UNREFERENCED_PARAMETER(base);
    ULONG temp;
    RtlCharToInteger(nptr, base, &temp);
    if (endptr != NULL) {
        const CHAR* ptr = nptr;
        while (*ptr >= '0' && *ptr <= '9') {
            ptr++;
        }
        *endptr = (CHAR*)ptr;
    }
    return temp;
}
#else
#define _strtol strtol
#define _strtoul strtoul
#endif

static
void
PrintHelp(
    ) {
    WriteOutput(
        "\n"
        "secnetperf usage:\n"
        "\n"
        "Server: secnetperf [options]\n"
        "\n"
        "  -bind:<addr>             A local IP address to bind to.\n"
        "  -port:<####>             The UDP port of the server. Ignored if \"bind\" is passed. (def:%u)\n"
        "  -serverid:<####>         The ID of the server (used for load balancing).\n"
        "  -cibir:<hex_bytes>       A CIBIR well-known idenfitier.\n"
        "  -delay:<####>[unit]      Delay, with an optional unit (def unit is us), to be introduced before the server responds to a request.\n"
        "  -delayType:<fixed/variable>    Optional delay type can be specified in conjunction with the 'delay' argument.\n"
        "                                 'fixed' - introduce the specified delay for each request (default).\n"
        "                                 'variable'- introduce a statistical variability to the specified delay (user mode only).\n"
        "\n"
        "Client: secnetperf -target:<hostname/ip> [options]\n"
        "\n"
        "  Remote options:\n"
        "  -ip:<0/4/6>              A hint for the resolving the hostname to an IP address. (def:0)\n"
        "  -port:<####>             The UDP port of the server. (def:%u)\n"
        "  -cibir:<hex_bytes>       A CIBIR well-known idenfitier.\n"
        "  -inctarget:<0/1>         Append unique ID to target hostname for each worker (def:1).\n"
        "\n"
        "  Local options:\n"
        "  -threads:<####>          The max number of worker threads to use.\n"
        "  -affinitize:<0/1>        Affinitizes worker threads to a core. (def:0)\n"
        #ifdef QUIC_COMPARTMENT_ID
        "  -comp:<####>             The network compartment ID to run in.\n"
        #endif
        "  -bind:<addr>             The local IP address(es)/port(s) to bind to.\n"
        "  -share:<0/1>             Shares the same local bindings. (def:0)\n"
        "\n"
        "  Config options:\n"
        "  -tcp:<0/1>               Disables/enables TCP usage (instead of QUIC). (def:0)\n"
        "  -tcplog:<0/1>            Disables/enables TCP packet level logging via eBPF. (def:0)\n"
        "  -encrypt:<0/1>           Disables/enables encryption. (def:1)\n"
        "  -pacing:<0/1>            Disables/enables send pacing. (def:1)\n"
        "  -sendbuf:<0/1>           Disables/enables send buffering. (def:0)\n"
        "  -ptput:<0/1>             Print throughput information. (def:0)\n"
        "  -pconn:<0/1>             Print connection statistics. (def:0)\n"
        "  -pstream:<0/1>           Print stream statistics. (def:0)\n"
        "  -platency<0/1>           Print latency statistics. (def:0)\n"
        "\n"
        "  Scenario options:\n"
        "  -scenario:<profile>      Scenario profile to use.\n"
        "                            - {upload, download, hps, rps, rps-multi, latency}.\n"
        "  -conns:<####>            The number of connections to use. (def:1)\n"
        "  -streams:<####>          The number of streams to send on at a time. (def:0)\n"
        "  -upload:<####>[unit]     The length of bytes to send on each stream, with an optional (time or length) unit. (def:0)\n"
        "  -download:<####>[unit]   The length of bytes to receive on each stream, with an optional (time or length) unit. (def:0)\n"
        "  -iosize:<####>           The size of each send request queued.\n"
        //"  -inline:<0/1>            Create new streams on callbacks. (def:0)\n"
        "  -rconn:<0/1>             Repeat the scenario at the connection level. (def:0)\n"
        "  -rstream:<0/1>           Repeat the scenario at the stream level. (def:0)\n"
        "  -runtime:<####>[unit]    The total runtime, with an optional unit (def unit is us). Only relevant for repeat scenarios. (def:0)\n"
        "\n"
        "Both (client & server) options:\n"
        "  -exec:<profile>          Execution profile to use.\n"
        "                            - {lowlat, maxtput, scavenger, realtime}.\n"
        "  -cc:<algo>               Congestion control algorithm to use.\n"
        "                            - {cubic, bbr}.\n"
        "  -pollidle:<time_us>      Amount of time to poll while idle before sleeping (default: 0).\n"
        "  -ecn:<0/1>               Enables/disables sender-side ECN support. (def:0)\n"
        "  -qeo:<0/1>               Allows/disallowes QUIC encryption offload. (def:0)\n"
#ifndef _KERNEL_MODE
        "  -io:<mode>               Configures a requested network IO model to be used.\n"
        "                            - {iocp, rio, xdp, qtip, epoll, kqueue}\n"
#else
        "  -io:<mode>               Configures a requested network IO model to be used.\n"
        "                            - {wsk}\n"
#endif // _KERNEL_MODE
        "  -cpu:<cpu_index>         Specify the processor(s) to use.\n"
        "  -cipher:<value>          Decimal value of 1 or more QUIC_ALLOWED_CIPHER_SUITE_FLAGS.\n"
        "  -highpri:<0/1>           Configures MsQuic to run threads at high priority. (def:0)\n"
        "\n",
        PERF_DEFAULT_PORT,
        PERF_DEFAULT_PORT
        );
}

QUIC_STATUS
QuicMainStart(
    _In_ int argc,
    _In_reads_(argc) _Null_terminated_ char* argv[],
    _In_ CXPLAT_EVENT* StopEvent,
    _In_opt_ const QUIC_CREDENTIAL_CONFIG* SelfSignedCredConfig
    ) {
    argc--; argv++; // Skip app name

    if (GetFlag(argc, argv, "?") || GetFlag(argc, argv, "help")) {
        PrintHelp();
        return QUIC_STATUS_INVALID_PARAMETER;
    }

    //
    // Try to see if there is a client target specified on the command line to
    // determine if we are a client or server.
    //
    const char* Target = TryGetTarget(argc, argv);

    TryGetValue(argc, argv, "maxruntime", &MaxRuntime);
    TryGetValue(argc, argv, "tcp", &UseTcp);
    TryGetValue(argc, argv, "tcplog", &EnableTcpLogging);

    QUIC_STATUS Status = QUIC_STATUS_OUT_OF_MEMORY;
    MsQuic = new(std::nothrow) MsQuicApi;
    if (!MsQuic || QUIC_FAILED(Status = MsQuic->GetInitStatus())) {
        WriteOutput("MsQuic failed To initialize, 0x%x.\n", Status);
        return Status;
    }

    uint8_t RawConfig[QUIC_GLOBAL_EXECUTION_CONFIG_MIN_SIZE + 256 * sizeof(uint16_t)] = {0};
    QUIC_GLOBAL_EXECUTION_CONFIG* Config = (QUIC_GLOBAL_EXECUTION_CONFIG*)RawConfig;
    Config->PollingIdleTimeoutUs = 0; // Default to no polling.
    bool SetConfig = false;

    const char* IoMode = GetValue(argc, argv, "io");
    if (IoMode) {
        MsQuicSettings Settings;
        if (IsValue(IoMode, "rio")) {
            Settings.SetRioEnabled(true);
        } else if (IsValue(IoMode, "xdp")) {
            Settings.SetXdpEnabled(true);
        } else if (IsValue(IoMode, "qtip")) {
            Settings.SetXdpEnabled(true);
            Settings.SetQtipEnabled(true);
        }
        Settings.SetGlobal();
    }

    const char* CpuStr;
    if ((CpuStr = GetValue(argc, argv, "cpu")) != nullptr) {
        SetConfig = true;
        if (_strtol(CpuStr, nullptr, 10) == -1) {
            for (uint32_t i = 0; i < CxPlatProcCount() && Config->ProcessorCount < 256; ++i) {
                Config->ProcessorList[Config->ProcessorCount++] = (uint16_t)i;
            }
        } else {
            do {
                if (*CpuStr == ',') CpuStr++;
                Config->ProcessorList[Config->ProcessorCount++] =
                    (uint16_t)_strtoul(CpuStr, (char**)&CpuStr, 10);
            } while (*CpuStr && Config->ProcessorCount < 256);
        }
    }

    TryGetValue(argc, argv, "highpri", &PerfDefaultHighPriority);
    if (PerfDefaultHighPriority) {
        Config->Flags |= QUIC_GLOBAL_EXECUTION_CONFIG_FLAG_HIGH_PRIORITY;
        SetConfig = true;
    }

    TryGetValue(argc, argv, "affinitize", &PerfDefaultAffinitizeThreads);
    if (PerfDefaultHighPriority) {
        Config->Flags |= QUIC_GLOBAL_EXECUTION_CONFIG_FLAG_AFFINITIZE;
        SetConfig = true;
    }

    if (TryGetValue(argc, argv, "pollidle", &Config->PollingIdleTimeoutUs)) {
        SetConfig = true;
    }

    if (SetConfig &&
        QUIC_FAILED(
        Status =
        MsQuic->SetParam(
            nullptr,
            QUIC_PARAM_GLOBAL_EXECUTION_CONFIG,
            (uint32_t)QUIC_GLOBAL_EXECUTION_CONFIG_MIN_SIZE + Config->ProcessorCount * sizeof(uint16_t),
            Config))) {
        WriteOutput("Failed to set execution config %d\n", Status);
        return Status;
    }

    const char* ScenarioStr = GetValue(argc, argv, "scenario");
    if (ScenarioStr != nullptr) {
        if (IsValue(ScenarioStr, "upload") ||
            IsValue(ScenarioStr, "download") ||
            IsValue(ScenarioStr, "hps")) {
            PerfDefaultExecutionProfile = QUIC_EXECUTION_PROFILE_TYPE_MAX_THROUGHPUT;
            TcpDefaultExecutionProfile = TCP_EXECUTION_PROFILE_MAX_THROUGHPUT;
        } else if (
            IsValue(ScenarioStr, "rps") ||
            IsValue(ScenarioStr, "rps-multi") ||
            IsValue(ScenarioStr, "latency")) {
            PerfDefaultExecutionProfile = QUIC_EXECUTION_PROFILE_LOW_LATENCY;
            TcpDefaultExecutionProfile = TCP_EXECUTION_PROFILE_LOW_LATENCY;
        } else {
            WriteOutput("Failed to parse scenario profile[%s]!\n", ScenarioStr);
            return QUIC_STATUS_INVALID_PARAMETER;
        }
    }

    const char* ExecStr = GetValue(argc, argv, "exec");
    if (ExecStr != nullptr) {
        if (IsValue(ExecStr, "lowlat")) {
            PerfDefaultExecutionProfile = QUIC_EXECUTION_PROFILE_LOW_LATENCY;
            TcpDefaultExecutionProfile = TCP_EXECUTION_PROFILE_LOW_LATENCY;
        } else if (IsValue(ExecStr, "maxtput")) {
            PerfDefaultExecutionProfile = QUIC_EXECUTION_PROFILE_TYPE_MAX_THROUGHPUT;
            TcpDefaultExecutionProfile = TCP_EXECUTION_PROFILE_MAX_THROUGHPUT;
        } else if (IsValue(ExecStr, "scavenger")) {
            PerfDefaultExecutionProfile = QUIC_EXECUTION_PROFILE_TYPE_SCAVENGER;
        } else if (IsValue(ExecStr, "realtime")) {
            PerfDefaultExecutionProfile = QUIC_EXECUTION_PROFILE_TYPE_REAL_TIME;
        } else {
            WriteOutput("Failed to parse execution profile[%s]!\n", ExecStr);
            return QUIC_STATUS_INVALID_PARAMETER;
        }
    }

    const char* CcName = GetValue(argc, argv, "cc");
    if (CcName != nullptr) {
        if (IsValue(CcName, "cubic")) {
            PerfDefaultCongestionControl = QUIC_CONGESTION_CONTROL_ALGORITHM_CUBIC;
        } else if (IsValue(CcName, "bbr")) {
            PerfDefaultCongestionControl = QUIC_CONGESTION_CONTROL_ALGORITHM_BBR;
        } else {
            WriteOutput("Failed to parse congestion control algorithm[%s], use cubic as default\n", CcName);
        }
    }

    TryGetValue(argc, argv, "ecn", &PerfDefaultEcnEnabled);
    TryGetValue(argc, argv, "qeo", &PerfDefaultQeoAllowed);

    // Initialize cellular ratio receiver
    // -cellular:0 = log only (record ratio, no algorithm change)
    // -cellular:1 = log + control (apply ratio-based gain)
    uint32_t CellularMode = UINT32_MAX;  // Not specified
    if (TryGetValue(argc, argv, "cellular", &CellularMode)) {
        WriteOutput("Initializing cellular ratio receiver...\n");
        if (CellularRatioInit()) {
            WriteOutput("Cellular ratio receiver initialized successfully\n");
            WriteOutput("Listening on: %s\n", CELLULAR_RATIO_SOCKET_PATH);
            if (CellularMode == 1) {
                g_CellularControlEnabled = 1;
                WriteOutput("Mode: LOG + CONTROL (ratio-based gain enabled)\n");
            } else {
                g_CellularControlEnabled = 0;
                WriteOutput("Mode: LOG ONLY (no algorithm change)\n");
            }
        } else {
            WriteOutput("Failed to initialize cellular ratio receiver\n");
        }
    }

    // Test mode: linear rate ramp
    uint32_t TestMode = 0;
    if (TryGetValue(argc, argv, "test", &TestMode) && TestMode == 1) {
        extern volatile int g_TestModeEnabled;
        g_TestModeEnabled = 1;
        WriteOutput("TEST MODE: Linear rate ramp 0 -> 50 Mbps over 60s\n");
    }

    // 初始化TCP日志器（使用新的接口）
    if (UseTcp && EnableTcpLogging) {
        WriteOutput("Initializing TCP packet level logging via ss command\n");
        
        TCP_LOGGER* Logger = TcpLoggerGetDefault();
        uint16_t TargetPort = (uint16_t)PERF_DEFAULT_PORT;
        
        // 重定向标准错误到标准输出
        dup2(STDOUT_FILENO, STDERR_FILENO);
        WriteOutput("Attempting to initialize TCP logger...\n");
        
        // 如果指定了特定端口，则使用该端口
        uint32_t PortValue;
        if (TryGetValue(argc, argv, "port", &PortValue)) {
            TargetPort = (uint16_t)PortValue;
        }
        
        // 设置默认日志文件路径 - 确保目录存在
        int mkdirResult = CreateLogDirectory();
        if (mkdirResult != 0) {
            WriteOutput("Warning: Failed to create log directory\n");
        }
        
        // 使用带时间戳的日志文件名
        time_t now = time(NULL);
        struct tm *tm_info = localtime(&now);
        char timestamp[32];
        strftime(timestamp, sizeof(timestamp), "%Y%m%d_%H%M%S", tm_info);
        char logFileName[64];
        char logFilePath[QUIC_LOG_PATH_MAX];
        snprintf(logFileName, sizeof(logFileName), "tcp_bbr_%s.txt", timestamp);
        QuicLogGetPath(logFilePath, sizeof(logFilePath), logFileName);
        
        TcpLoggerSetLogFile(Logger, logFilePath);
        WriteOutput("Log file will be written to: %s\n", logFilePath);
        
        if (QUIC_SUCCEEDED(TcpLoggerInitialize(Logger, 100000, TargetPort))) {
            WriteOutput("TCP logger initialized successfully\n");
            
            // Configure logger options
            BOOLEAN EnableConsoleOutput = FALSE;
            TryGetValue(argc, argv, "ptput", &EnableConsoleOutput);
            
            // 尝试获取采样间隔参数
            uint32_t SamplingInterval = 100; // 默认采样间隔100ms
            TryGetValue(argc, argv, "tcplog_interval", &SamplingInterval);
            if (SamplingInterval < 10) SamplingInterval = 10; // 至少10ms
            
            WriteOutput("Using TCP logging sampling interval: %ums\n", SamplingInterval);
            
            // 设置采样间隔和控制台输出
            TcpLoggerSetOutputOptions(Logger, EnableConsoleOutput, SamplingInterval);
            
            // 在启动前手动测试ss命令，检查是否可以执行
            WriteOutput("Testing ss command availability...\n");
            FILE* testPipe = popen("ss -h 2>&1", "r");
            if (testPipe) {
                char testBuf[128];
                if (fgets(testBuf, sizeof(testBuf), testPipe) != NULL) {
                    WriteOutput("ss command test output: %s", testBuf);
                }
                pclose(testPipe);
            } else {
                WriteOutput("Warning: Unable to test ss command\n");
            }
            
            // Start the logger
            if (QUIC_SUCCEEDED(TcpLoggerStart(Logger))) {
                WriteOutput("TCP logging started\n");
            } else {
                WriteOutput("Failed to start TCP logger\n");
            }
        } else {
            WriteOutput("Failed to initialize TCP logger\n");
        }
    }

    uint32_t WatchdogTimeout = 0;
    if (TryGetValue(argc, argv, "watchdog", &WatchdogTimeout) && WatchdogTimeout != 0) {
        Watchdog = new(std::nothrow) CxPlatWatchdog(WatchdogTimeout, "perf_watchdog", true);
    }

#ifndef _KERNEL_MODE
    WorkerPool = CxPlatWorkerPoolCreate(nullptr);
#endif

    const CXPLAT_UDP_DATAPATH_CALLBACKS DatapathCallbacks = {
        PerfServer::DatapathReceive,
        PerfServer::DatapathUnreachable
    };
    Status = CxPlatDataPathInitialize(0, &DatapathCallbacks, &TcpEngine::TcpCallbacks, WorkerPool, &Datapath);
    if (QUIC_FAILED(Status)) {
#ifndef _KERNEL_MODE
        CxPlatWorkerPoolDelete(WorkerPool);
#endif
        WriteOutput("Datapath for shutdown failed to initialize: %d\n", Status);
        return Status;
    }

    if (Target) {
        Client = new(std::nothrow) PerfClient;
        if ((QUIC_SUCCEEDED(Status = Client->Init(argc, argv, Target)) &&
             QUIC_SUCCEEDED(Status = Client->Start(StopEvent)))) {
            return QUIC_STATUS_SUCCESS;
        }
    } else {
        CXPLAT_FRE_ASSERT(SelfSignedCredConfig);
        Server = new(std::nothrow) PerfServer(SelfSignedCredConfig);
        if ((QUIC_SUCCEEDED(Status = Server->Init(argc, argv)) &&
             QUIC_SUCCEEDED(Status = Server->Start(StopEvent)))) {
            return QUIC_STATUS_SUCCESS;
        }
    }

    WriteOutput("\nPlease run 'secnetperf -help' for command line options.\n");

    return Status; // QuicMainFree is called on failure
}

QUIC_STATUS
QuicMainWaitForCompletion(
    ) {
    return Client ? Client->Wait((int)MaxRuntime) : Server->Wait((int)MaxRuntime);
}

void
QuicMainFree(
    )
{
    delete Client;
    Client = nullptr;
    delete Server;
    Server = nullptr;

    // Clean up cellular ratio receiver
    if (EnableCellularRatio) {
        CellularRatioCleanup();
        WriteOutput("Cellular ratio receiver cleaned up\n");
    }

    // Clean up TCP logger if TCP mode with logging was enabled
    if (UseTcp && EnableTcpLogging) {
        TCP_LOGGER* Logger = TcpLoggerGetDefault();
        
        WriteOutput("TCP Packet Logging Summary:\n");
        TcpLoggerPrintAll(Logger);
        
        // Stop and clean up the logger
        TcpLoggerStop(Logger);
        TcpLoggerCleanup(Logger);
        WriteOutput("TCP logging stopped and cleaned up\n");
    }
    
    delete MsQuic;
    MsQuic = nullptr;

    if (Datapath) {
        CxPlatDataPathUninitialize(Datapath);
#ifndef _KERNEL_MODE
        CxPlatWorkerPoolDelete(WorkerPool);
#endif
        Datapath = nullptr;
    }

    delete Watchdog;
    Watchdog = nullptr;
}

uint32_t QuicMainGetExtraDataLength() {
    return Client ? Client->GetExtraDataLength() : 0;
}

void
QuicMainGetExtraData(
    _Out_writes_bytes_(Length) uint8_t* Data,
    _In_ uint32_t Length
    )
{
    CXPLAT_FRE_ASSERT(Client);
    Client->GetExtraData(Data, Length);
}

const char* TimeUnits[] = { "m", "ms", "us", "s" };
const uint64_t TimeMult[] = { 60 * 1000 * 1000, 1000, 1, 1000 * 1000 };
const char* SizeUnits[] = { "gb", "mb", "kb", "b" };
const uint64_t SizeMult[] = { 1000 * 1000 * 1000, 1000 * 1000, 1000, 1 };
const char* CountUnits[] = { "cpu" };
uint64_t CountMult[] = { 1 };

_Success_(return != false)
template <typename T>
bool
TryGetVariableUnitValue(
    _In_ int argc,
    _In_reads_(argc) _Null_terminated_ char* argv[],
    _In_z_ const char** names,
    _Out_ T * pValue,
    _Out_opt_ bool* isTimed
    )
{
    if (isTimed) *isTimed = false; // Default

    // Search for the first matching name.
    char* value = nullptr;
    while (*names && (value = (char*)GetValue(argc, argv, *names)) == nullptr) {
        names++;
    }
    if (!value) { return false; }

    // Search to see if the value has a time unit specified at the end.
    for (uint32_t i = 0; i < ARRAYSIZE(TimeUnits); ++i) {
        size_t len = strlen(TimeUnits[i]);
        if (len < strlen(value) &&
            _strnicmp(value + strlen(value) - len, TimeUnits[i], len) == 0) {
            if (isTimed) *isTimed = true;
            value[strlen(value) - len] = '\0';
            *pValue = (T)(atoi(value) * TimeMult[i]);
            return true;
        }
    }

    // Search to see if the value has a size unit specified at the end.
    for (uint32_t i = 0; i < ARRAYSIZE(SizeUnits); ++i) {
        size_t len = strlen(SizeUnits[i]);
        if (len < strlen(value) &&
            _strnicmp(value + strlen(value) - len, SizeUnits[i], len) == 0) {
            value[strlen(value) - len] = '\0';
            *pValue = (T)(atoi(value) * SizeMult[i]);
            return true;
        }
    }

    // Search to see if the value has a count unit specified at the end.
    for (uint32_t i = 0; i < ARRAYSIZE(CountUnits); ++i) {
        size_t len = strlen(CountUnits[i]);
        if (len < strlen(value) &&
            _strnicmp(value + strlen(value) - len, CountUnits[i], len) == 0) {
            value[strlen(value) - len] = '\0';
            *pValue = (T)(atoi(value) * CountMult[i]);
            return true;
        }
    }

    // Default to bytes if no unit is specified.
    *pValue = (T)atoi(value);
    return true;
}

_Success_(return != false)
template <typename T>
bool
TryGetVariableUnitValue(
    _In_ int argc,
    _In_reads_(argc) _Null_terminated_ char* argv[],
    _In_z_ const char* name,
    _Out_ T * pValue,
    _Out_opt_ bool* isTimed
    )
{
    const char* names[] = { name, nullptr };
    return TryGetVariableUnitValue(argc, argv, names, pValue, isTimed);
}

/// <summary>
/// Explicit template instantiation
/// </summary>
_Success_(return != false)
template
bool
TryGetVariableUnitValue<uint32_t>(
    _In_ int argc,
    _In_reads_(argc) _Null_terminated_ char* argv[],
    _In_z_ const char* name,
    _Out_ uint32_t * pValue,
    _Out_opt_ bool* isTimed
    );

_Success_(return != false)
template
bool
TryGetVariableUnitValue<uint64_t>(
    _In_ int argc,
    _In_reads_(argc) _Null_terminated_ char* argv[],
    _In_z_ const char** names,
    _Out_ uint64_t * pValue,
    _Out_opt_ bool* isTimed
    );
