#include <cstdlib>
#include <iostream>
#include <sstream>
#include <fstream>
#include <string>
#include <memory>
#include <utility>
#include <boost/asio.hpp>
#include <unistd.h> 
#include <sys/wait.h>

#define ACCEPT 1
#define REJECT 0

using boost::asio::ip::tcp; // use TCP

struct socks_req {
    unsigned char vn;
    unsigned char cd;
    unsigned short dst_port;
    std::string dst_ip;
    std::string user_id;
    bool is_socks4a;
    std::string domain_name;
};

void build_reply(unsigned char* buf, unsigned char cd, unsigned short port, const std::string& ip){
    buf[0] = 0; // VN
    buf[1] = cd;
    buf[2] = port / 256;
    buf[3] = port % 256;
            
    int ip1, ip2, ip3, ip4;
    sscanf(ip.c_str(), "%d.%d.%d.%d", &ip1, &ip2, &ip3, &ip4);

    buf[4] = ip1;
    buf[5] = ip2;
    buf[6] = ip3;
    buf[7] = ip4;
}

class bind_session : public std::enable_shared_from_this<bind_session>{
    public:
        bind_session(tcp::socket socket, const socks_req& req) : socket_(std::move(socket)), dst_socket_(socket_.get_executor()), acceptor_(socket_.get_executor()), req_(req) {}

        void start(){
            start_bind();
        }

    private:
        tcp::socket socket_;
        tcp::socket dst_socket_;
        tcp::acceptor acceptor_;
        socks_req req_;
        char c_to_d_buf_[4096];
        char d_to_c_buf_[4096];
        unsigned char reply_buf_[8];

        void write_to_c(const size_t len){
            auto self = shared_from_this();
            
            boost::asio::async_write(
                socket_,
                boost::asio::buffer(d_to_c_buf_, len),
                [this, self](boost::system::error_code ec, std::size_t){
                    if(!ec)
                        read_from_d();
                    else
                        close_socket();
                }
            );
        }

        void write_to_d(const size_t len){
            auto self = shared_from_this();
            
            boost::asio::async_write(
                dst_socket_,
                boost::asio::buffer(c_to_d_buf_, len),
                [this, self](boost::system::error_code ec, std::size_t){
                    if(!ec)
                        read_from_c();
                    else
                        close_socket();
                }
            );
        }

        void read_from_c(){
            auto self = shared_from_this();
            socket_.async_read_some(
                boost::asio::buffer(c_to_d_buf_),
                [this, self](boost::system::error_code ec, std::size_t len){
                    if (ec || len == 0) {
                        close_socket();
                        return;
                    }

                    write_to_d(len);
                }
            );
        }

        void read_from_d(){
            auto self = shared_from_this();
            dst_socket_.async_read_some(
                boost::asio::buffer(d_to_c_buf_),
                [this, self](boost::system::error_code ec, std::size_t len){
                    if (ec || len == 0) {
                        close_socket();
                        return;
                    }

                    write_to_c(len);
                }
            );
        }

        void start_relay(){
            read_from_c();
            read_from_d();
        }

        void close_socket(){
            boost::system::error_code ignored;

            socket_.shutdown(tcp::socket::shutdown_both, ignored);
            socket_.close(ignored);

            dst_socket_.shutdown(tcp::socket::shutdown_both, ignored);
            dst_socket_.close(ignored);

            acceptor_.close(ignored);
        }

        void send_reject_reply(unsigned char cd, unsigned short port, const std::string& ip){
            build_reply(reply_buf_, cd, port, ip);
            
            auto self = shared_from_this();
            boost::asio::async_write(
                socket_, 
                boost::asio::buffer(reply_buf_), 
                [this, self, cd](boost::system::error_code ec, std::size_t){
                    close_socket();
                }
            );
        }

        void send_second_reply(){
            build_reply(reply_buf_, 90, acceptor_.local_endpoint().port(), socket_.local_endpoint().address().to_string());

            auto self = shared_from_this();

            boost::asio::async_write(
                socket_,
                boost::asio::buffer(reply_buf_),
                [this, self](boost::system::error_code ec, std::size_t) {
                    if (ec) {
                        close_socket();
                        return;
                    }

                    start_relay();
                }
            );
        }

        void accept_connection(){
            auto self = shared_from_this();
            
            acceptor_.async_accept(
                dst_socket_,
                [this, self](boost::system::error_code ec) {
                    if (ec) {
                        send_reject_reply(91, 0, "0.0.0.0");
                        return;
                    }

                    send_second_reply();
                }
            );
        }

        void send_first_reply(const unsigned short port){
            build_reply(reply_buf_, 90, port, socket_.local_endpoint().address().to_string());

            auto self = shared_from_this();
            boost::asio::async_write(
                socket_,
                boost::asio::buffer(reply_buf_),
                [this, self](boost::system::error_code ec, size_t){
                    if(ec){
                        close_socket();
                        return;
                    }
                    accept_connection();
                }
            );
        }

        void start_bind(){
            boost::system::error_code ec;
            tcp::endpoint endpoint(tcp::v4(), 0); // Let OS pick a free port
            
            acceptor_.open(endpoint.protocol(), ec);
            if(ec){
                send_reject_reply(91, 0, "0.0.0.0");
                return;
            }

            acceptor_.set_option(tcp::acceptor::reuse_address(true), ec);
            if(ec){
                send_reject_reply(91, 0, "0.0.0.0");
                return;
            }

            acceptor_.bind(endpoint, ec);
            if(ec){
                send_reject_reply(91, 0, "0.0.0.0");
                return;
            }

            acceptor_.listen(boost::asio::socket_base::max_listen_connections, ec);
            if(ec){
                send_reject_reply(91, 0, "0.0.0.0");
                return;
            }
            
            unsigned short bind_port = acceptor_.local_endpoint().port();

            send_first_reply(bind_port);
        }
};

class connect_session : public std::enable_shared_from_this<connect_session>{
    public:
        connect_session(tcp::socket socket, const socks_req& req) : socket_(std::move(socket)), dst_socket_(socket_.get_executor()), req_(req) {}

        void start() {
            do_connect();
        }

    private:
        tcp::socket socket_;
        tcp::socket dst_socket_;
        socks_req req_;
        char c_to_d_buf_[4096];
        char d_to_c_buf_[4096];
        unsigned char reply_buf_[8];

        void close_socket(){
            boost::system::error_code ignored;

            socket_.shutdown(tcp::socket::shutdown_both, ignored);
            socket_.close(ignored);

            dst_socket_.shutdown(tcp::socket::shutdown_both, ignored);
            dst_socket_.close(ignored);
        }

        void write_to_c(const size_t len){
            auto self = shared_from_this();
            
            boost::asio::async_write(
                socket_,
                boost::asio::buffer(d_to_c_buf_, len),
                [this, self](boost::system::error_code ec, std::size_t){
                    if(!ec)
                        read_from_d();
                    else
                        close_socket();
                }
            );
        }

        void write_to_d(const size_t len){
            auto self = shared_from_this();
            
            boost::asio::async_write(
                dst_socket_,
                boost::asio::buffer(c_to_d_buf_, len),
                [this, self](boost::system::error_code ec, std::size_t){
                    if(!ec)
                        read_from_c();
                    else
                        close_socket();
                }
            );
        }

        void read_from_c(){
            auto self = shared_from_this();
            socket_.async_read_some(
                boost::asio::buffer(c_to_d_buf_),
                [this, self](boost::system::error_code ec, std::size_t len){
                    if (ec || len == 0) {
                        close_socket();
                        return;
                    }

                    write_to_d(len);
                }
            );
        }

        void read_from_d(){
            auto self = shared_from_this();
            dst_socket_.async_read_some(
                boost::asio::buffer(d_to_c_buf_),
                [this, self](boost::system::error_code ec, std::size_t len){
                    if (ec || len == 0) {
                        close_socket();
                        return;
                    }

                    write_to_c(len);
                }
            );
        }

        void start_relay(){
            read_from_c();
            read_from_d();
        }

        void send_reply(unsigned char cd, unsigned short port, const std::string& ip){
            build_reply(reply_buf_, cd, port, ip);
            
            auto self = shared_from_this();
            boost::asio::async_write(
                socket_, 
                boost::asio::buffer(reply_buf_), 
                [this, self, cd](boost::system::error_code ec, std::size_t){
                    if(!ec && cd == 90)
                        start_relay();
                    else
                        close_socket();
                }
            );
        }

        void do_connect(){
            auto self = shared_from_this();
            tcp::endpoint dst_endpoint(boost::asio::ip::make_address(req_.dst_ip), req_.dst_port);

            dst_socket_.async_connect(
                dst_endpoint,
                [this, self](boost::system::error_code ec){
                    if(!ec)
                        send_reply(90, 0, "0.0.0.0");
                    else
                        send_reply(91, 0, "0.0.0.0");
                }
            );
        }
};

class session : public std::enable_shared_from_this<session>{
    public:
        session(tcp::socket socket) : socket_(std::move(socket)) {}
        
        void start(){
            socks_req req = parse_socks_req();

            if (req.vn != 4) {
                print_info(req, REJECT);
                send_reply(91, 0, "0.0.0.0");
                return;
            }

            if (req.cd != 1 && req.cd != 2) {
                print_info(req, REJECT);
                send_reply(91, 0, "0.0.0.0");
                return;
            }

            if (!check_firewall(req)) {
                print_info(req, REJECT);
                send_reply(91, 0, "0.0.0.0");
                return;
            }

            print_info(req, ACCEPT);

            if(req.cd == 1)
                std::make_shared<connect_session>(std::move(socket_), req)->start();   
            else if(req.cd == 2)
                std::make_shared<bind_session>(std::move(socket_), req)->start();   
        }

    private:
        tcp::socket socket_;

        std::string ip_to_str(unsigned char ip1, unsigned char ip2, unsigned char ip3, unsigned char ip4){
            return std::to_string(ip1) + "." + std::to_string(ip2) + "." + std::to_string(ip3) + "." + std::to_string(ip4);
        }

        std::string read_userid_or_domain(){
            std::string res;
            char c;

            while (true) {
                boost::asio::read(socket_, boost::asio::buffer(&c, 1)); // &c is just a ptr, 1 tells asio to read 1 byte
                if (c == '\0')
                    break;
                res += c;
            }

            return res;
        }

        std::string resolve_domain(socks_req req){
            tcp::resolver resolver(socket_.get_executor());
            auto endpoints = resolver.resolve(req.domain_name, ""); // if giving port, return ip+port endpoint

            return endpoints.begin()->endpoint().address().to_string();
        }

        socks_req parse_socks_req(){
            socks_req req;
            unsigned char header[8];

            // read until the buffer is full 
            boost::asio::read(socket_, boost::asio::buffer(header)); // no length because asio knows read 8 bytes by array type

            req.vn = header[0];
            req.cd = header[1];
            req.dst_port = header[2] * 256 + header[3];
            req.dst_ip = ip_to_str(header[4], header[5], header[6], header[7]);
            req.user_id = read_userid_or_domain();
            req.is_socks4a = (header[4] == 0 && header[5] == 0 && header[6] == 0 && header[7] != 0);
            if(req.is_socks4a){
                req.domain_name = read_userid_or_domain();
                req.dst_ip = resolve_domain(req);
            }

            return req;
        }

        bool check_firewall(const socks_req& req){
            std::fstream file("socks.conf");
            
            if(!file) return true; // default to accect all

            std::string s1, s2, s3;
            while(file >> s1 >> s2 >> s3){
                if(s1 != "permit") continue;
                if(req.cd == 1 && s2 != "c") continue;
                if(req.cd == 2 && s2 != "b") continue;

                if(ip_match(req.dst_ip, s3)) return true;
            }

            return false;
        }

        bool ip_match(const std::string& ip, const std::string& rule_ip){
            std::stringstream ip_ss(ip), rule_ss(rule_ip);
            std::string ip_parse, rule_parse;

            while(std::getline(ip_ss, ip_parse, '.') && std::getline(rule_ss, rule_parse, '.')){
                if(rule_parse == "*") continue;
                
                if(ip_parse != rule_parse) return false;
            }

            return true;
        }

        void send_reply(unsigned char cd, unsigned short port, const std::string& ip){
            unsigned char reply[8];

            reply[0] = 0; // VN
            reply[1] = cd;
            reply[2] = port / 256;
            reply[3] = port % 256;
            
            int ip1, ip2, ip3, ip4;
            sscanf(ip.c_str(), "%d.%d.%d.%d", &ip1, &ip2, &ip3, &ip4);

            reply[4] = ip1;
            reply[5] = ip2;
            reply[6] = ip3;
            reply[7] = ip4;

            boost::asio::write(socket_, boost::asio::buffer(reply));
        }

        void print_info(const socks_req& req, const int accept){
            std::cout<<"<S_IP>: "<<socket_.remote_endpoint().address().to_string()<<std::endl;
            std::cout<<"<S_PORT>: "<<socket_.remote_endpoint().port()<<std::endl;
            std::cout<<"<D_IP>: "<<req.dst_ip<<std::endl;
            std::cout<<"<D_PORT>: "<<req.dst_port<<std::endl;
            if(req.cd == 1) std::cout<<"<Command>: "<<"CONNECT"<<std::endl;
            else if(req.cd == 2) std::cout<<"<Command>: "<<"BIND"<<std::endl;
            if(accept) std::cout<<"<Reply>: "<<"Accept"<<std::endl;
            else std::cout<<"<Reply>: "<<"Reject"<<std::endl;
        }
};

void sigchld_handler(int sig){
    while(waitpid(-1, NULL, WNOHANG) > 0);
}

class server{
    public:
        server(boost::asio::io_context& io_context, short port) : io_context_(io_context), acceptor_(io_context, tcp::endpoint(tcp::v4(), port)){
        // listen to port and create a session when a connection comes 
            signal(SIGCHLD, sigchld_handler);
            do_accept();
        }

    private:
        void do_accept(){
            acceptor_.async_accept(
                [this](boost::system::error_code ec, tcp::socket socket){
                    if (!ec){
                        io_context_.notify_fork(boost::asio::io_context::fork_prepare);
                        pid_t pid = fork();
                        if(pid == 0){
                            //child
                            io_context_.notify_fork(boost::asio::io_context::fork_child);
                            acceptor_.close();
                            std::make_shared<session>(std::move(socket))->start();
                            return;
                        } else {
                            //parent
                            io_context_.notify_fork(boost::asio::io_context::fork_parent);
                            socket.close();
                        }
                    }

                    do_accept(); // accept next connection
                }
            );
        }

    boost::asio::io_context& io_context_;
    tcp::acceptor acceptor_;
};

int main(int argc, char* argv[]){
    try
    {
        if (argc != 2) {
            std::cerr << "Usage: ./socks_server <port>\n";
            return 1;
        }

        boost::asio::io_context io_context;

        server s(io_context, std::atoi(argv[1]));

        io_context.run();
    }
    catch (std::exception& e)
    {
        std::cerr << "Exception: " << e.what() << "\n";
    }

    return 0;
}