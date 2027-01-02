// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "server.h"

#include "configmanager.h"
#include "scheduler.h"
#include "tools.h"

extern Scheduler g_scheduler;

namespace {

struct ConnectBlock
{
	std::chrono::steady_clock::time_point lastAttempt;
	std::chrono::steady_clock::time_point blockTime = std::chrono::steady_clock::time_point::min();
	uint32_t count = 1;
};

bool isLoopbackAddress(const Connection::Address& addr)
{
	if (addr.is_loopback()) {
		return true;
	}
	if (addr.is_v6()) {
		const auto v6 = addr.to_v6();
		if (v6.is_v4_mapped()) {
			return boost::asio::ip::make_address_v4(boost::asio::ip::v4_mapped, v6).is_loopback();
		}
	}
	return false;
}

bool acceptConnection(const Connection::Address& clientIP)
{
	// Optionally exempt loopback addresses (127.0.0.1 / ::1 / ::ffff:127.0.0.1)
	// from per-IP flood throttling when running behind a local reverse proxy or local load tests.
	if (isLoopbackAddress(clientIP) && getBoolean(ConfigManager::BYPASS_LOOPBACK_THROTTLE)) {
		return true;
	}

	static std::recursive_mutex mu;
	std::lock_guard lock{mu};

	auto currentTime = std::chrono::steady_clock::now();

	static std::map<Connection::Address, ConnectBlock> ipConnectMap;
	auto it = ipConnectMap.find(clientIP);
	if (it == ipConnectMap.end()) {
		ipConnectMap.emplace(clientIP, ConnectBlock{.lastAttempt = currentTime});
		return true;
	}

	ConnectBlock& connectBlock = it->second;
	if (connectBlock.blockTime > currentTime) {
		connectBlock.blockTime += 250ms;
		return false;
	}

	auto timeDiff = currentTime - connectBlock.lastAttempt;
	connectBlock.lastAttempt = currentTime;
	if (timeDiff <= 5s) {
		if (++connectBlock.count > 5) {
			connectBlock.count = 0;
			if (timeDiff <= 500ms) {
				connectBlock.blockTime = currentTime + 3s;
				return false;
			}
		}
	} else {
		connectBlock.count = 1;
	}
	return true;
}

boost::asio::ip::address getListenAddress()
{
	if (getBoolean(ConfigManager::BIND_ONLY_GLOBAL_ADDRESS)) {
		return boost::asio::ip::make_address(getString(ConfigManager::IP));
	}
	return boost::asio::ip::address_v6::any();
}

void openAcceptor(std::weak_ptr<ServicePort> weak_service, uint16_t port)
{
	if (const auto& service = weak_service.lock()) {
		boost::asio::post(service->getStrand(), [service, port]() { service->open(port); });
	}
}

} // namespace

ServiceManager::~ServiceManager() { stop(); }

void ServiceManager::die() { io_context.stop(); }

void ServiceManager::run()
{
	assert(!running);
	running = true;
	const int32_t workers = std::max<int32_t>(1, getNumber(ConfigManager::NETWORK_WORKERS));
	std::vector<std::thread> netWorkers;
	netWorkers.reserve(static_cast<size_t>(workers - 1));
	for (int32_t i = 1; i < workers; ++i) {
		netWorkers.emplace_back([this]() {
			io_context.run();
		});
	}
	io_context.run();
	for (auto& t : netWorkers) {
		if (t.joinable()) {
			t.join();
		}
	}
	/* network thread */
}

void ServiceManager::stop()
{
	if (!running) {
		return;
	}

	running = false;

	for (auto&& servicePort : acceptors | std::views::values | std::views::as_const) {
		try {
			boost::asio::post(servicePort->getStrand(), [servicePort]() { servicePort->onStopServer(); });
		} catch (boost::system::system_error& e) {
			std::cout << "[ServiceManager::stop] Network Error: " << e.what() << std::endl;
		}
	}

	acceptors.clear();

	death_timer.expires_after(3s);
	death_timer.async_wait([this](const boost::system::error_code&) { die(); });
}

ServicePort::~ServicePort() { close(); }

bool ServicePort::is_single_socket() const { return !services.empty() && services.front()->is_single_socket(); }

std::string ServicePort::get_protocol_names() const
{
	if (services.empty()) {
		return std::string();
	}

	std::string str = services.front()->get_protocol_name();
	for (size_t i = 1; i < services.size(); ++i) {
		str.push_back(',');
		str.push_back(' ');
		str.append(services[i]->get_protocol_name());
	}
	return str;
}

void ServicePort::accept()
{
	if (!acceptor) {
		return;
	}

	auto connection = ConnectionManager::getInstance().createConnection(io_context, shared_from_this());
	acceptor->async_accept(connection->getSocket(),
	                       recycled([connection, thisPtr = shared_from_this()](const boost::system::error_code& error) {
		                       thisPtr->onAccept(connection, error);
	                       }));
}

void ServicePort::onAccept(std::shared_ptr<Connection> connection, const boost::system::error_code& error)
{
	if (!error) {
		if (services.empty()) {
			return;
		}

		const auto& remote_ip = connection->initializeIP();
		if (remote_ip.is_unspecified() || acceptConnection(remote_ip)) {
			const auto service = services.front();
			if (service->is_single_socket()) {
				connection->accept(service->make_protocol(connection));
			} else {
				connection->accept();
			}
		} else {
			connection->close(Connection::FORCE_CLOSE);
		}

		accept();
	} else if (error != boost::asio::error::operation_aborted) {
		if (!pendingStart) {
			close();
			pendingStart = true;
			g_scheduler.addEvent(createSchedulerTask(
			    15s, [serverPort = this->serverPort, service = std::weak_ptr<ServicePort>(shared_from_this())]() {
				    openAcceptor(service, serverPort);
			    }));
		}
	}
}

std::shared_ptr<Protocol> ServicePort::make_protocol(NetworkMessage& msg,
                                                     const std::shared_ptr<Connection>& connection) const
{
	uint8_t protocolID = msg.getByte();
	for (auto& service : services) {
		if (protocolID != service->get_protocol_identifier()) {
			continue;
		}
		return service->make_protocol(connection);
	}
	return nullptr;
}

void ServicePort::onStopServer() { close(); }

void ServicePort::open(uint16_t port)
{
	namespace ip = boost::asio::ip;

	close();

	serverPort = port;
	pendingStart = false;

	try {
		auto address = getListenAddress();

		acceptor = std::make_unique<ip::tcp::acceptor>(strand, ip::tcp::endpoint{address, serverPort});
		if (address.is_v6()) {
			ip::v6_only option;
			acceptor->get_option(option);
			if (option) {
				boost::system::error_code err;
				acceptor->set_option(ip::v6_only{false}, err);
				if (err) {
					std::cout << "[Warning - ServicePort::open] Enabling IPv4 support failed: " << err.message()
					          << std::endl;
				}
			}
		}
		acceptor->set_option(ip::tcp::no_delay{true});

		accept();
	} catch (boost::system::system_error& e) {
		std::cout << "[ServicePort::open] Error: " << e.what() << std::endl;

		pendingStart = true;
		g_scheduler.addEvent(createSchedulerTask(
		    15s, [port, service = std::weak_ptr<ServicePort>(shared_from_this())]() { openAcceptor(service, port); }));
	}
}

void ServicePort::close()
{
	if (acceptor && acceptor->is_open()) {
		boost::system::error_code error;
		acceptor->close(error);
	}
}

bool ServicePort::add_service(const std::shared_ptr<ServiceBase>& service)
{
	if (std::any_of(services.begin(), services.end(), [](const auto& svc) { return svc->is_single_socket(); })) {
		return false;
	}

	services.push_back(service);
	return true;
}
