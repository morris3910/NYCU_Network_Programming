#include <cstdlib>
#include <iostream>
#include <sstream>
#include <fstream>
#include <string>
#include <memory>
#include <vector>
#include <deque>
#include <boost/asio.hpp>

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

struct Info {
    std::string host, port, file;
};

std::vector<Info> parse_query(const std::string query){
    std::vector<Info> res(5);

    std::istringstream is(query);
    std::string token;

    while(std::getline(is, token, '&')){
        std::size_t eq = token.find('=');
        if (eq == std::string::npos) continue;

        std::string key = token.substr(0, eq);
        std::string val = token.substr(eq + 1);

        if (key.size() < 2) continue;
        char type = key[0];   // h/p/f
        int idx  = key[1] - '0';  // 0~4

        if (idx < 0 || idx > 4) continue;

        if(type == 'h') res[idx].host = val;
        else if(type == 'p') res[idx].port = val;
        else if(type == 'f') res[idx].file = val;
    }

    return res;
}

// convert a string to HTML format
std::string html_escape(const std::string& str){
    std::string res;
    for(char c : str){
        if(c == '<') res += "&lt;"; // lt -> less than
        else if(c == '>') res += "&gt;"; // gt -> greater than
        else if(c == '&') res += "&amp;"; // ampersand
        else if(c == '\'') res += "&apos;"; // Apostrophe
        else if(c == '\n') res += "&NewLine;"; // HTML's newline
        else if(c == '\r') {}  // ignore \r
        else res += c;
    }
    return res;
}

class session;

class remoteSession : public std::enable_shared_from_this<remoteSession>{
    public :
        remoteSession(boost::asio::io_context& io, 
                      int id, 
                      const std::string& host,
                      const std::string& port,
                      const std::string& filename,
                      std::shared_ptr<session> sess
                     ) : id_(id), host_(host), port_(port), resolver_(io), socket_(io), sess_(sess), finished_(false){
                        file_.open("test_case/" + filename);
                     };
        void start() {
            do_resolve();
        }
    private : 
        // DNS query
        void do_resolve(){
            auto self = shared_from_this();
            resolver_.async_resolve(host_, port_, 
                [this, self](boost::system::error_code ec, tcp::resolver::results_type endpoints){
                    if (!ec) do_connect(endpoints);
                    else {
                        std::string msg = "resolve error: " + ec.message() + "\n"; 
                        std::cerr << msg;
                        print_output(id_, msg);
                        finish();
                    }
                }
            );
        }

        void do_connect(tcp::resolver::results_type endpoints) {
            auto self = shared_from_this();
            boost::asio::async_connect(socket_, endpoints,
                [this, self](boost::system::error_code ec, tcp::endpoint){
                    if (!ec) do_read();
                    else {
                        std::string msg = "connect error: " + ec.message() + "\n"; 
                        std::cerr << msg;
                        print_output(id_, msg);
                        finish();
                    }
                }
            );
        }

        void send(const std::string& msg);
        void finish();

        void print_output(int id, const std::string& str) {
            std::string msg = "<script>document.getElementById('s" + std::to_string(id) + "').innerHTML += '" + html_escape(str) +  "';</script>\n";
            send(msg);
        }

        void print_command(int id, const std::string& cmd) {
            std::string msg = "<script>document.getElementById('s" + std::to_string(id) + "').innerHTML += '<b>" + html_escape(cmd) + "</b>';</script>\n";
            send(msg);
        }

        void do_read(){
            auto self = shared_from_this();
            // read until %
            boost::asio::async_read_until(socket_, buf_, "% ",
                [this, self](boost::system::error_code ec, std::size_t /*len*/) {
                    if (!ec) {
                        std::istream is(&buf_);
                        std::string str{
                            std::istreambuf_iterator<char>(is),
                            std::istreambuf_iterator<char>()
                        };

                        print_output(id_, str);

                        std::string cmd;
                        if (std::getline(file_, cmd)) {
                            // remove \r
                            if (!cmd.empty() && cmd.back() == '\r')
                                cmd.pop_back();

                            print_command(id_, cmd + "\n");

                            do_write(cmd + "\n");
                        } else {
                            finish();
                        }
                    } else {
                        finish();
                    }
                }
            );
        }

        // send cmd
        void do_write(const std::string& cmd) {
            auto self = shared_from_this();
            write_buf_ = cmd;
            boost::asio::async_write(socket_,
                boost::asio::buffer(write_buf_),
                [this, self](boost::system::error_code ec, std::size_t /*len*/) {
                    if (!ec) do_read();
                    else finish();
                }
            );
        }

        int id_;
        std::string host_;
        std::string port_;
        tcp::resolver resolver_;
        tcp::socket socket_;
        boost::asio::streambuf buf_;
        std::ifstream file_;
        std::string write_buf_;
        std::shared_ptr<session> sess_; 
        bool finished_;
};

// Inherit template class "std::enable_shared_from_this<T>" to get "shared_from_this()" method.
// With shared_from_this(), we can create a smart ptr pointing to itself. 
// With shared_ptr, we can avoid session to be deleted before we run callback.
class session : public std::enable_shared_from_this<session>{
    public:
        session(tcp::socket socket, boost::asio::io_context& ioc)
            : socket_(std::move(socket)), writing_(false), ioc_(ioc),
              active_remotes_(0), close_after_writes_(false) {}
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

        void enqueue_write(const std::string& data) {
            write_queue_.push_back(data);
            if (!writing_) do_write_next();
        }

        void remote_done() {
            if (active_remotes_ > 0) active_remotes_--;
            if (active_remotes_ == 0) close_when_done();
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

        void do_write_next() {
            if (write_queue_.empty()) {
                writing_ = false;
                if (close_after_writes_) {
                    boost::system::error_code ignored_ec;
                    socket_.shutdown(tcp::socket::shutdown_both, ignored_ec);
                    socket_.close(ignored_ec);
                }
                return;
            }
            writing_ = true;
            auto self = shared_from_this();
            write_buf_ = write_queue_.front();
            write_queue_.pop_front();
            boost::asio::async_write(socket_,
                boost::asio::buffer(write_buf_),
                [this, self](boost::system::error_code ec, std::size_t) {
                    if (!ec) do_write_next();
                    else writing_ = false;
                });
        }

        void do_read() {
            auto self = shared_from_this();
            boost::asio::async_read_until(socket_, buf_, "\r\n\r\n",
                [this, self](boost::system::error_code ec, std::size_t) {
                    if (ec) return;
                    std::istream is(&buf_);
                    std::string str{
                        std::istreambuf_iterator<char>(is),
                        std::istreambuf_iterator<char>()
                    };
                    HTTP_req req = parse_HTTP(str, socket_);

                    if (req.cgi == "/panel.cgi") {
                        handle_panel();
                    } else if (req.cgi == "/console.cgi") {
                        handle_console(req);
                    } else {
                        // 404
                        std::string resp = "HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\n";
                        enqueue_write(resp);
                        close_when_done();
                    }
                });
        }

        void handle_panel() {
            std::string html =
                "HTTP/1.1 200 OK\r\n"
                "Content-Type: text/html\r\n"
                "Connection: close\r\n\r\n"
                R"(<!DOCTYPE html>
                <html><head>
                <meta charset="UTF-8"/>
                <title>NP Project 3 Panel</title>
                <link rel="stylesheet" href="https://cdn.jsdelivr.net/npm/bootstrap@4.5.3/dist/css/bootstrap.min.css"/>
                </head><body>
                <div class="container mt-4">
                <h2>NP Project 3 Panel</h2>
                <form action="/console.cgi">
                <table class="table table-bordered">
                <thead><tr>
                <th>#</th><th>Host</th><th>Port</th><th>Input File</th>
                </tr></thead>
                <tbody>)";

            // sessions
            for (int i = 0; i < 5; i++) {
                std::string si = std::to_string(i);
                html += "<tr><td>Session " + std::to_string(i+1) + "</td>";
                html += "<td><input name=\"h" + si + "\" class=\"form-control\"/></td>";
                html += "<td><input name=\"p" + si + "\" class=\"form-control\"/></td>";
                html += "<td><select name=\"f" + si + "\" class=\"form-control\">";
                html += "<option value=\"\"></option>";
                for (int f = 1; f <= 5; f++)
                    html += "<option>t" + std::to_string(f) + ".txt</option>";
                html += "</select></td></tr>";
            }

            html += R"(</tbody></table>
                    <button type="submit" class="btn btn-primary">Run</button>
                    </form></div></body></html>)";

            enqueue_write(html);
            close_when_done();
        }

        void handle_console(const HTTP_req& req) {
            auto sessions = parse_query(req.query);

            std::string html =
                "HTTP/1.1 200 OK\r\n"
                "Content-Type: text/html\r\n"
                "Cache-Control: no-cache\r\n"
                "Connection: close\r\n\r\n"
                R"(<!DOCTYPE html><html><head>
                <meta charset="UTF-8"/>
                <title>NP Project 3 Console</title>
                <link rel="stylesheet" href="https://cdn.jsdelivr.net/npm/bootstrap@4.5.3/dist/css/bootstrap.min.css"/>
                <style>
                * { font-family: 'Source Code Pro', monospace; font-size:1rem!important; }
                body { background:#212529; }
                pre { color:#cccccc; }
                b   { color:#01b468; }
                </style></head><body>
                <table class="table table-dark table-bordered"><thead><tr>)";

            int id = 0;
            for (auto& s : sessions)
                if (!s.host.empty())
                    html += "<th>" + s.host + ":" + s.port + "</th>";
            html += "</tr></thead><tbody><tr>";
            id = 0;
            for (auto& s : sessions)
                if (!s.host.empty())
                    html += "<td><pre id=\"s" + std::to_string(id++) +
                            "\" class=\"mb-0\"></pre></td>";
            html += "</tr></tbody></table></body></html>\n";

            enqueue_write(html);

            active_remotes_ = 0;
            for (auto& s : sessions)
                if (!s.host.empty())
                    active_remotes_++;

            if (active_remotes_ == 0) {
                close_when_done();
                return;
            }

            auto self = shared_from_this();
            id = 0;
            for (auto& s : sessions) {
                if (s.host.empty()) continue;
                std::make_shared<remoteSession>(
                    ioc_, id++, s.host, s.port, s.file, self
                )->start();
            }
        }

        void close_when_done() {
            close_after_writes_ = true;
            if (!writing_ && write_queue_.empty()) {
                boost::system::error_code ignored_ec;
                socket_.shutdown(tcp::socket::shutdown_both, ignored_ec);
                socket_.close(ignored_ec);
            }
        }

        tcp::socket socket_;
        boost::asio::streambuf buf_; // it grows itself
        std::deque<std::string> write_queue_;
        std::string write_buf_;
        bool writing_;
        boost::asio::io_context& ioc_; 
        int active_remotes_;
        bool close_after_writes_;
};

void remoteSession::send(const std::string& msg) {
    sess_->enqueue_write(msg);
}

void remoteSession::finish() {
    if (finished_) return;
    finished_ = true;

    boost::system::error_code ignored_ec;
    socket_.shutdown(tcp::socket::shutdown_both, ignored_ec); // shutdown_both -> close read and write
    socket_.close(ignored_ec);

    sess_->remote_done();
}

class server{
    public:
        server(boost::asio::io_context& io_context, short port) : acceptor_(io_context, tcp::endpoint(tcp::v4(), port)),  ioc_(io_context){
        // listen to port and create a session when a connection comes 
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
                        std::make_shared<session>(std::move(socket), ioc_)->start();
                    }

                    do_accept(); // accept next connection
                }
            );
        }

    tcp::acceptor acceptor_;
    boost::asio::io_context& ioc_;
};

int main(int argc, char* argv[]) {
    if (argc != 2) {
        std::cerr << "Usage: cgi_server.exe <port>\n";
        return 1;
    }
    try {
        boost::asio::io_context ioc;
        server s(ioc, std::atoi(argv[1]));
        ioc.run();
    } catch (std::exception& e) {
        std::cerr << "Exception: " << e.what() << "\n";
    }
}
