
#include "local-host.hpp"
#include "ixwebsocket/IXWebSocketMessage.h"
#include "ixwebsocket/IXWebSocketMessageType.h"

#include <memory>

#include <ixwebsocket/IXWebSocketServer.h>

/* Initialize Web Socket Server */
bool LocalHostServer::Start(){

	if(Running.load())
	{
		if(OnLog) OnLog("[LuauPP] Server Already Running");
		return true;
	}

	Server = std::make_unique<ix::WebSocketServer>(49173, "127.0.0.1");
    Server->setOnClientMessageCallback(
        [this](
			std::shared_ptr<ix::ConnectionState> ConnectionState,
           ix::WebSocket& WebSocket,
           const ix::WebSocketMessagePtr& Message
		) 
		{
			if(Message->type == ix::WebSocketMessageType::Open){
				if(OnLog) OnLog("[LuauPP] Client Connected: '" + ConnectionState->getRemoteIp() + "'");
				Send(" _TestTestTest_ ");
				if(OnLog) OnLog("[LuauPP] Firing '17' Bytes(const char[17]). .. ...");
			}
			else if(Message->type == ix::WebSocketMessageType::Message){
				if(OnLog) OnLog("[Roblox-Studio] " + Message->str);
			}
			else if(Message->type == ix::WebSocketMessageType::Close){
				if(OnLog) OnLog("[Luau-Server] Client Disconnected");
			}
		}       
	);

	auto Result = Server->listen();
	if (!Result.first) {
		if(OnLog) OnLog("[Localhost] Failed to listen: " + Result.second);
		Server.reset();
		return false;
	}

	Server->start();
	Running.store(true);

	return true;
}

/* Make The Server Wait */
void LocalHostServer::Wait(){

	if(!Server || !Running.load()){
		return;
	}

	Server->wait();
	Running.store(false);
}

/* Stop Server Execution */
void LocalHostServer::Stop(){

    if (!Server || !Running.load()) {
        return;
    }

    Server->stop();
    Running.store(false);
}

/* Return Running Status */
bool LocalHostServer::IsRunning() const{
    return Running.load();
}

/* Send A Message To Server */
bool LocalHostServer::Send(const std::string& Message){

	if(!Server || !Running.load()){
		return false;
	}

	auto Clients = Server->getClients();
	if(Clients.empty())
	{
		return false;
	}

	for(auto& Client : Clients){
		if(Client->getReadyState() == ix::ReadyState::Open){
			auto Result = Client->send(Message);

			if(!Result.success){
				return false;
			}
		}
	}

	return true;
}
