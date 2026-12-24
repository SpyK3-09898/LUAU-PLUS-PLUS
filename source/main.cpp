
#include "local-host.hpp"

#ifdef _WIN32
    #include <corecrt.h>
#endif
#include <zip.h>
#include <linenoise.hpp>

#include <string>
#include <vector>
#include <thread>
#include <fstream>
#include <iostream>
#include <charconv>
#include <algorithm>
#include <filesystem>
#include <system_error>
#include <cstdint>
#include <mutex>
#include <limits>
#include <stdexcept>

#ifdef _WIN32
    #include <Windows.h>
	#include <tlhelp32.h>
#elif defined(__linux__)
    #include <signal.h>
    #include <unistd.h>
    #include <limits.h>
    #include <sys/wait.h>
    #include <fcntl.h>
#elif defined(__APPLE__)
    #include <libproc.h>
    #include <signal.h>
    #include <unistd.h>
    #include <mach-o/dyld.h>
    #include <sys/wait.h>
    #include <fcntl.h>
#endif


namespace {

#ifdef _WIN32
bool ReadExact(HANDLE Handle, void* Buffer, size_t Size){
    auto* Data = static_cast<char*>(Buffer);
    while(Size){
        DWORD Read = 0;
        DWORD Chunk = static_cast<DWORD>(std::min<size_t>(Size, std::numeric_limits<DWORD>::max()));
        if(!ReadFile(Handle, Data, Chunk, &Read, nullptr) || Read == 0)
            return false;
        Data += Read;
        Size -= Read;
    }
    return true;
}
#else
bool ReadExact(int Fd, void* Buffer, size_t Size){
    auto* Data = static_cast<char*>(Buffer);
    while(Size){
        ssize_t Read = read(Fd, Data, Size);
        if(Read < 0 && errno == EINTR)
            continue;
        if(Read <= 0)
            return false;
        Data += Read;
        Size -= static_cast<size_t>(Read);
    }
    return true;
}
#endif

template<typename Handle>
void ReadLogs(Handle Pipe){
    while(true){
        uint32_t Size = 0;
        if(!ReadExact(Pipe, &Size, sizeof(Size)))
            break;
        if(Size > 16 * 1024 * 1024)
            break;

        std::string Message(Size, '\0');
        if(Size && !ReadExact(Pipe, Message.data(), Size))
            break;

        linenoise::HideLine();
        std::cout << Message << '\n' << std::flush;
        linenoise::ShowLine();
    }
}

void RunTerminal(){
    while(true){
        std::string Line;
        bool Quit = linenoise::Readline("Luau++> ", Line);
        if(Quit || Line == "stop" || Line == "exit" || Line == "quit")
            break;
        if(!Line.empty())
            std::cout << "Unknown command: " << Line << " (use stop to stop the server)\n" << std::flush;
    }
}

}

std::filesystem::path GetExecutablePath() 
{
	#ifdef _WIN32
		std::wstring buffer(32768, L'\0');

		DWORD size = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));

		if (size == 0 || size >= buffer.size())
			throw std::runtime_error("Failed to get executable path");

		buffer.resize(size);
		return buffer;

	#elif defined(__linux__)
		std::string buffer(PATH_MAX, '\0');

		ssize_t size = readlink("/proc/self/exe", buffer.data(), buffer.size());

		if (size == -1 || static_cast<size_t>(size) >= buffer.size())
			throw std::runtime_error("Failed to get executable path");

		buffer.resize(size);
		return buffer;

	#elif defined(__APPLE__)
		uint32_t size = 0;
		_NSGetExecutablePath(nullptr, &size);

		std::string buffer(size, '\0');

		if (_NSGetExecutablePath(buffer.data(), &size) != 0)
			throw std::runtime_error("Failed to get executable path");

		return std::filesystem::canonical(buffer);

	#else
		#error Unsupported platform
	#endif
}

/* CLI Controller */
class CmdLineInterface{

	private:
		LocalHostServer Server;
		std::thread ServerThread;

		/* Execute '-init' Command */
		void CmdInit()
		{
			std::filesystem::path ExecPath = GetExecutablePath();
			std::filesystem::path ZipPath = ExecPath.parent_path().parent_path().parent_path() / "templates/EmptyGameTemplate.zip";
			std::filesystem::path WorkDir = std::filesystem::current_path();
			std::filesystem::path GameMarker = WorkDir / ".lppgame";
			std::filesystem::path OutDir = WorkDir / "out";

			if(std::filesystem::exists(GameMarker)){
				char Answer;

				std::cout << "A Luau++ project already exists here. Recreate? [y/n]: ";
				std::cin >> Answer;

				if(Answer != 'y' && Answer != 'Y')
					return;
			}

			int ZipErr = 0;
			zip_t* Arch = zip_open(ZipPath.string().c_str(), ZIP_RDONLY, &ZipErr);
			if(!Arch){
				zip_error_t Error;
				zip_error_init_with_code(&Error, ZipErr);

				std::string Message = zip_error_strerror(&Error);
				zip_error_fini(&Error);

				throw std::runtime_error("Cannot Open Zip: " + Message);
			}

			auto SetLock = [&](bool Lock){
				if(!std::filesystem::exists(OutDir))
					return;

#if defined(_WIN32)
				std::wstring OutCmd = L"icacls \"" + OutDir.wstring() + L"\" " +
					(Lock ? L"/deny \"*S-1-1-0:(OI)(CI)(DE,DC)\"" : L"/remove:d *S-1-1-0") + L" >nul";
				std::wstring RootCmd = L"icacls \"" + WorkDir.wstring() + L"\" " +
					(Lock ? L"/deny \"*S-1-1-0:(DC)\"" : L"/remove:d *S-1-1-0") + L" >nul";

				if(_wsystem(OutCmd.c_str()) != 0 || _wsystem(RootCmd.c_str()) != 0)
					throw std::runtime_error("Cannot Change Permissions: "+OutDir.string());
#else
				auto Apply = [Lock](const std::filesystem::path& Dir){
					std::filesystem::permissions(Dir,
						Lock ? std::filesystem::perms::owner_write | std::filesystem::perms::group_write | std::filesystem::perms::others_write
							: std::filesystem::perms::owner_write,
						Lock ? std::filesystem::perm_options::remove : std::filesystem::perm_options::add);
				};

				std::vector<std::filesystem::path> Dirs{OutDir};
				Apply(OutDir);

				for(const auto& Entry : std::filesystem::recursive_directory_iterator(OutDir))
					if(Entry.is_directory() && !Entry.is_symlink())
						Dirs.push_back(Entry.path());

				for(const auto& Dir : Dirs)
					Apply(Dir);
#endif
			};

			SetLock(false);

			zip_int64_t Entries = zip_get_num_entries(Arch, 0);

			for(zip_uint64_t i = 0; i < static_cast<zip_uint64_t>(Entries); i++){
				const char* Name = zip_get_name(Arch, i, 0);

				if(!Name || !*Name)
					continue;

				std::string EntryName = Name;
				std::replace(EntryName.begin(), EntryName.end(), '\\', '/');

				std::filesystem::path RelativePath(EntryName);

				if(RelativePath.is_absolute() || RelativePath.has_root_name() ||
					std::find(RelativePath.begin(), RelativePath.end(), "..") != RelativePath.end()){
					zip_close(Arch);
					throw std::runtime_error("Invalid ZIP entry path: "+EntryName);
				}

				std::filesystem::path OutputPath = WorkDir / RelativePath;

				if(EntryName.back() == '/'){
					std::filesystem::create_directories(OutputPath);
					continue;
				}

				if(std::filesystem::exists(OutputPath))
					std::filesystem::remove_all(OutputPath);

				std::filesystem::create_directories(OutputPath.parent_path());

				zip_file_t* File = zip_fopen_index(Arch, i, 0);

				if(!File){
					zip_close(Arch);
					throw std::runtime_error("Cannot Read ZIP Entry: "+EntryName);
				}

				std::ofstream Output(OutputPath, std::ios::binary);

				if(!Output){
					zip_fclose(File);
					zip_close(Arch);
					throw std::runtime_error("Cannot Create File: "+OutputPath.string());
				}

				char Buffer[8192];
				zip_int64_t Bytes;

				while((Bytes = zip_fread(File, Buffer, sizeof(Buffer))) > 0)
					Output.write(Buffer, Bytes);

				zip_fclose(File);
				Output.close();

				if(Bytes < 0 || !Output){
					zip_close(Arch);
					throw std::runtime_error("Failed to Extract: "+EntryName);
				}
			}

			zip_close(Arch);

			std::filesystem::create_directories(OutDir);

#if defined(_WIN32)
			DWORD Attr = GetFileAttributesW(OutDir.c_str());

			if(Attr != INVALID_FILE_ATTRIBUTES)
				SetFileAttributesW(OutDir.c_str(), Attr | FILE_ATTRIBUTE_HIDDEN);
#elif defined(__APPLE__)
			struct stat Info;

			if(stat(OutDir.c_str(), &Info) == 0)
				chflags(OutDir.c_str(), Info.st_flags | UF_HIDDEN);
#else
			std::filesystem::path HiddenList = WorkDir / ".hidden";
			std::ifstream Input(HiddenList);
			std::string Line;
			bool Listed = false;

			while(std::getline(Input, Line))
				if(Line == "out")
					Listed = true;

			if(!Listed)
				std::ofstream(HiddenList, std::ios::app) << "\nout\n";
#endif

			SetLock(true);

			std::cout << "Project Started On: "+WorkDir.string();
		}

		/* Execute '-localhost' Command */
		void CmdLocalHost()
		{
#ifdef _WIN32
			wchar_t PipeValue[64]{};

			if(!GetEnvironmentVariableW(L"LPP_LOG_PIPE", PipeValue, 64)){
				SECURITY_ATTRIBUTES Sa{};
				Sa.nLength = sizeof(Sa);
				Sa.bInheritHandle = TRUE;

				HANDLE LogRead = nullptr;
				HANDLE LogWrite = nullptr;
				if(!CreatePipe(&LogRead, &LogWrite, &Sa, 0))
					throw std::runtime_error("Cannot Create Localhost Pipe");

				SetHandleInformation(LogRead, HANDLE_FLAG_INHERIT, 0);

				HANDLE NullInput = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &Sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
				HANDLE NullOutput = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &Sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
				if(NullInput == INVALID_HANDLE_VALUE || NullOutput == INVALID_HANDLE_VALUE){
					CloseHandle(LogRead);
					CloseHandle(LogWrite);
					throw std::runtime_error("Cannot Open NUL Device");
				}

				std::filesystem::path Exe = GetExecutablePath();
				std::wstring Cmd = L"\"" + Exe.wstring() + L"\" -localhost";
				std::wstring HandleText = std::to_wstring(reinterpret_cast<uintptr_t>(LogWrite));
				SetEnvironmentVariableW(L"LPP_LOG_PIPE", HandleText.c_str());

				STARTUPINFOW Si{};
				Si.cb = sizeof(Si);
				Si.dwFlags = STARTF_USESTDHANDLES;
				Si.hStdInput = NullInput;
				Si.hStdOutput = NullOutput;
				Si.hStdError = NullOutput;
				PROCESS_INFORMATION Pi{};

				BOOL Created = CreateProcessW(Exe.c_str(), Cmd.data(), nullptr, nullptr, TRUE,
					CREATE_NEW_PROCESS_GROUP, nullptr, nullptr, &Si, &Pi);
				SetEnvironmentVariableW(L"LPP_LOG_PIPE", nullptr);
				CloseHandle(NullInput);
				CloseHandle(NullOutput);
				CloseHandle(LogWrite);

				if(!Created){
					CloseHandle(LogRead);
					throw std::runtime_error("Cannot Start Localhost");
				}

				std::cout << "LocalHost PID: " << Pi.dwProcessId << std::endl;
				std::thread LogThread(ReadLogs<HANDLE>, LogRead);
				RunTerminal();
				TerminateProcess(Pi.hProcess, 0);
				WaitForSingleObject(Pi.hProcess, INFINITE);
				CloseHandle(Pi.hThread);
				CloseHandle(Pi.hProcess);
				if(LogThread.joinable())
					LogThread.join();
				CloseHandle(LogRead);
				return;
			}

			uintptr_t RawHandle = static_cast<uintptr_t>(_wcstoui64(PipeValue, nullptr, 10));
			HANDLE LogPipe = reinterpret_cast<HANDLE>(RawHandle);
			auto WriteMutex = std::make_shared<std::mutex>();
			Server.OnLog = [LogPipe, WriteMutex](const std::string& Message){
				std::lock_guard<std::mutex> Lock(*WriteMutex);
				uint32_t Size = static_cast<uint32_t>(Message.size());
				DWORD Written = 0;
				if(!WriteFile(LogPipe, &Size, sizeof(Size), &Written, nullptr) || Written != sizeof(Size)) return;
				size_t Offset = 0;
				while(Offset < Message.size()){
					DWORD Chunk = 0;
					DWORD Count = static_cast<DWORD>(std::min<size_t>(Message.size() - Offset, std::numeric_limits<DWORD>::max()));
					if(!WriteFile(LogPipe, Message.data() + Offset, Count, &Chunk, nullptr) || Chunk == 0) return;
					Offset += Chunk;
				}
			};
#else
			int Pipe[2];

			if(pipe(Pipe) < 0)
				throw std::runtime_error("Cannot Start Localhost");

			pid_t Pid = fork();

			if(Pid < 0){
				close(Pipe[0]);
				close(Pipe[1]);
				throw std::runtime_error("Cannot Start Localhost");
			}

			if(Pid > 0){
				close(Pipe[1]);
				std::cout << "LocalHost PID: " << Pid << std::endl;
				std::thread LogThread(ReadLogs<int>, Pipe[0]);
				RunTerminal();
				kill(Pid, SIGTERM);
				waitpid(Pid, nullptr, 0);
				if(LogThread.joinable())
					LogThread.join();
				close(Pipe[0]);
				return;
			}

			close(Pipe[0]);
			setsid();
			int NullFd = open("/dev/null", O_RDWR);
			if(NullFd >= 0){
				dup2(NullFd, STDIN_FILENO);
				dup2(NullFd, STDOUT_FILENO);
				dup2(NullFd, STDERR_FILENO);
				if(NullFd > STDERR_FILENO)
					close(NullFd);
			}
			auto WriteMutex = std::make_shared<std::mutex>();
			Server.OnLog = [Fd = Pipe[1], WriteMutex](const std::string& Message){
				std::lock_guard<std::mutex> Lock(*WriteMutex);
				uint32_t Size = static_cast<uint32_t>(Message.size());
				const char* Header = reinterpret_cast<const char*>(&Size);
				size_t Offset = 0;
				while(Offset < sizeof(Size)){
					ssize_t Count = write(Fd, Header + Offset, sizeof(Size) - Offset);
					if(Count < 0 && errno == EINTR) continue;
					if(Count <= 0) return;
					Offset += static_cast<size_t>(Count);
				}
				Offset = 0;
				while(Offset < Message.size()){
					ssize_t Count = write(Fd, Message.data() + Offset, Message.size() - Offset);
					if(Count < 0 && errno == EINTR) continue;
					if(Count <= 0) return;
					Offset += static_cast<size_t>(Count);
				}
			};
#endif

			if(Server.Start()){
				if(Server.OnLog) Server.OnLog("[LuauPP] Waiting For Clients");
				Server.Wait();
			}
		}

	public:

		/* Execute A Command */
		void Execute(const std::string& Cmd, const std::vector<std::string>& Args)
		{
			if(Cmd == "-init"){
				CmdInit();
			} else if (Cmd == "-localhost"){
				if(Args.size() == 0)
					CmdLocalHost();
				else if(Args[0] == "stop" || Args[0] == "list"){
					std::string Action = Args[0];
					bool ValidArgs = Action == "stop" ? Args.size() <= 2 : Args.size() == 1;
					bool Found = false;
					bool HasTarget = Action == "stop" && Args.size() == 2;
					unsigned long long TargetPID = 0;

					if(HasTarget){
						const std::string& PIDArg = Args[1];

						auto [Ptr, Error] = std::from_chars(
							PIDArg.data(),
							PIDArg.data() + PIDArg.size(),
							TargetPID
						);

						if(Error != std::errc{} || Ptr != PIDArg.data() + PIDArg.size() || TargetPID == 0)
							ValidArgs = false;
					}

					if(!ValidArgs)
						std::cout << "Usage: -localhost list | stop [PID]\n";
					else{
				#ifdef _WIN32
						HANDLE Snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);

						if(Snapshot != INVALID_HANDLE_VALUE){
							PROCESSENTRY32 Entry{};
							Entry.dwSize = sizeof(Entry);

							if(Process32First(Snapshot, &Entry)){
								do{
									std::string Name = Entry.szExeFile;
									DWORD PID = Entry.th32ProcessID;

									if(Name.find("Luau++") == std::string::npos)
										continue;

									if(PID == GetCurrentProcessId())
										continue;

									if(HasTarget && TargetPID != PID)
										continue;

									Found = true;

									if(Action == "list")
										std::cout << "[" << PID << "] " << Name << '\n';
									else{
										HANDLE Process = OpenProcess(PROCESS_TERMINATE, FALSE, PID);

										if(Process){
											TerminateProcess(Process, 0);
											CloseHandle(Process);
										}
									}
								}while(Process32Next(Snapshot, &Entry));
							}

							CloseHandle(Snapshot);
						}

				#elif defined(__APPLE__)
						int Size = proc_listpids(PROC_ALL_PIDS, 0, nullptr, 0);

						if(Size > 0){
							std::vector<pid_t> PIDs(Size / sizeof(pid_t) + 1024);

							int Count = proc_listpids(PROC_ALL_PIDS, 0, PIDs.data(), PIDs.size() * sizeof(pid_t));

							for(int i = 0; i < Count / sizeof(pid_t); i++){
								pid_t PID = PIDs[i];

								if(PID <= 0)
									continue;

								if(PID == getpid())
									continue;

								if(HasTarget && TargetPID != (unsigned long long)PID)
									continue;

								char Path[PROC_PIDPATHINFO_MAXSIZE]{};

								if(proc_pidpath(PID, Path, sizeof(Path)) <= 0)
									continue;

								std::string Name = std::filesystem::path(Path).filename().string();

								if(Name.find("Luau++") == std::string::npos)
									continue;

								Found = true;

								if(Action == "list")
									std::cout << "[" << PID << "] " << Name << '\n';
								else
									kill(PID, SIGTERM);
							}
						}

				#elif defined(__linux__)
						std::error_code Error;

						std::filesystem::directory_iterator It(
							"/proc",
							std::filesystem::directory_options::skip_permission_denied,
							Error
						);

						std::filesystem::directory_iterator End;

						for(; !Error && It != End; It.increment(Error)){
							std::string PIDText = It->path().filename().string();

							int PID = 0;

							auto [Ptr, ParseError] = std::from_chars(
								PIDText.data(),
								PIDText.data() + PIDText.size(),
								PID
							);

							if(ParseError != std::errc{} || Ptr != PIDText.data() + PIDText.size() || PID <= 0)
								continue;

							if(PID == getpid())
								continue;

							if(HasTarget && TargetPID != (unsigned long long)PID)
								continue;

							std::error_code PathError;
							auto Path = std::filesystem::read_symlink(It->path() / "exe", PathError);

							if(PathError)
								continue;

							std::string Name = Path.filename().string();

							if(Name.find("Luau++") == std::string::npos)
								continue;

							Found = true;

							if(Action == "list")
								std::cout << "[" << PID << "] " << Name << '\n';
							else
								kill(PID, SIGTERM);
						}
				#endif

						if(!Found)
							std::cout << "No Luau++ processes found.\n";
					}
				}
			}
		}

		~CmdLineInterface()
		{
			Server.Stop();
			if(ServerThread.joinable())
				ServerThread.join();
		}
};

int main(int argc, char* argv[]){

	ix::initNetSystem();

	if(argc == 1){
		return 1;
	}

	std::string Cmd = argv[1];
	std::vector<std::string> Args;

	for(int i = 2; i < argc; i++){
		Args.push_back(argv[i]);
	}

	CmdLineInterface CLI;
	CLI.Execute(Cmd, Args);

	ix::uninitNetSystem();
}