#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>
#include <memory>
#include <utility>
#include <boost/asio.hpp>
#include <unistd.h> 
#include <sys/wait.h>

using boost::asio::ip::tcp; // use TCP

struct HTTP_req {
    std::string method;
    std::string uri;
    std::string cgi;
    std::string query;
    std::string host;
    std::string server_ip;
    std::string server_port;
    std::string remote_ip;
    std::string remote_port;
};

// Inherit template class "std::enable_shared_from_this<T>" to get "shared_from_this()" method.
// With shared_from_this(), we can create a smart ptr pointing to itself. 
// With shared_ptr, we can avoid session to be deleted before we run callback.
class session : public std::enable_shared_from_this<session>{
    public:
        session(tcp::socket socket) : socket_(std::move(socket)) {}
        // Why move ? 
        // Boost don't have copy constructor.
        // Cause copy make two objs thought they have same socket connection, it will raise error when closing socket.
        /*
                Session(tcp::socket socket) {
                    socket_ = std::move(socket);
                }

                Don't write this way.
                Cause C++ will use Default Constructor to create an empty socket_ first.
                But tcp::socket need an io_context to create a socket, so it will raise an error.
        */

        void start(){
            do_read();
        }

    private:
        HTTP_req parse_HTTP(const std::string& str, const tcp::socket& socket){
            HTTP_req res;
            std::stringstream ss(str);

            ss >> res.method >> res.uri;
            bool isQuery = 0;
            for(int i = 0; i < (int)res.uri.length(); i++){
                if(res.uri[i] == '?') {isQuery = 1; continue;}
                if(!isQuery) res.cgi += res.uri[i];
                else res.query += res.uri[i];
            }

            std::string tmp;
            while(ss >> tmp){
                if(tmp == "Host:"){
                    ss >> res.host;
                    break;
                }
            }

            res.server_ip = socket.local_endpoint().address().to_string();
            res.remote_ip = socket.remote_endpoint().address().to_string();
            res.server_port = std::to_string(socket.local_endpoint().port());
            res.remote_port = std::to_string(socket.remote_endpoint().port());

            return res;
        }

        void exec_cgi(const HTTP_req& req, int socket_fd){
            std::string cgi = req.cgi.substr(1); // parse /console.cgi to console.cgi
            pid_t pid = fork();

            if (pid < 0){
                std::string msg = "fork failed\n";
                write(STDERR_FILENO, msg.c_str(), msg.length());
                return;
            } else if(pid == 0){
                // child process
                setenv("REQUEST_METHOD" , req.method.c_str()     , 1);
                setenv("REQUEST_URI"    , req.uri.c_str()        , 1);
                setenv("QUERY_STRING"   , req.query.c_str()      , 1);
                setenv("SERVER_PROTOCOL", "HTTP/1.1"             , 1);
                setenv("HTTP_HOST"      , req.host.c_str()       , 1);
                setenv("SERVER_ADDR"    , req.server_ip.c_str()  , 1);
                setenv("SERVER_PORT"    , req.server_port.c_str(), 1);
                setenv("REMOTE_ADDR"    , req.remote_ip.c_str()  , 1);
                setenv("REMOTE_PORT"    , req.remote_port.c_str(), 1);

                dup2(socket_fd, STDIN_FILENO);
                dup2(socket_fd, STDOUT_FILENO);
                dup2(socket_fd, STDERR_FILENO);
                close(socket_fd);

                // send Content-Type
                std::string msg = "HTTP/1.1 200 OK\r\n";
                write(STDOUT_FILENO, msg.c_str(), msg.length());

                char* argv[] = { (char*)cgi.c_str(), nullptr };
                execv(("./" + cgi).c_str(), argv);

                
                msg = "execv failed: " + cgi + "\n";
                write(STDERR_FILENO, msg.c_str(), msg.length());
                exit(1);
            } else{
                // parent process
                close(socket_fd);
            }
        }

        void do_read(){
            auto self(shared_from_this()); // a shared ptr points to do_read()
            boost::asio::async_read_until(socket_, buf_, "\r\n\r\n",
                // callback func.
                [this, self](boost::system::error_code ec, std::size_t /*length*/){
                    if (!ec){
                        std::istream is(&buf_); 
                        std::string str{
                            std::istreambuf_iterator<char>(is), // ptr to ss
                            std::istreambuf_iterator<char>()    // EOF
                        };

                        HTTP_req req = parse_HTTP(str, socket_);

                        int fd = socket_.native_handle(); // get socket's fd
                        exec_cgi(req, fd);
                    }
                }
            );
        }

    tcp::socket socket_;
    boost::asio::streambuf buf_; // it grows itself
};

void sigchld_handler(int sig){
    while(waitpid(-1, NULL, WNOHANG) > 0);
}

class server{
    public:
        server(boost::asio::io_context& io_context, short port) : acceptor_(io_context, tcp::endpoint(tcp::v4(), port)){
        // listen to port and create a session when a connection comes 
            signal(SIGCHLD, sigchld_handler);
            do_accept();
        }

    private:
        void do_accept(){
            acceptor_.async_accept(
                [this](boost::system::error_code ec, tcp::socket socket){
                    if (!ec){
                        /*
                            Create a session obj in Heap and return a shared_ptr.

                            equals to : 
                                Session* raw = new Session(std::move(socket));
                                std::shared_ptr<Session> s(raw);
                        */
                        std::make_shared<session>(std::move(socket))->start();
                    }

                    do_accept(); // accept next connection
                }
            );
        }

    tcp::acceptor acceptor_;
};

int main(int argc, char* argv[]){
    try
    {
        if (argc != 2) {
            std::cerr << "Usage: ./http_server <port>\n";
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