#include "mainwindow.h"
#include "filetransferworker.h"
#include "ui_mainwindow.h"
#include <QMessageBox>
#include <QApplication>
#include <QGraphicsScene>
#include <QGraphicsPixmapItem>
#include <QDir>
#include <QFileDialog>
#include <QThread>
#include <QSettings>
#include <QDebug>
#include <QFile>
#include <libssh2.h>
#include <QEvent>
#include <QObject>
#include <QMenu>
#include <QDesktopServices>
#include <QUrl>
#include <QProcess>
#include <QInputDialog>
#include <QFileInfo>
#include <QStyle>
#include <QClipboard>
#include <QMimeDatabase>
#include <QMimeType>
#include "filetreewidget.h"
#include <QImageReader>
#include <QStandardPaths>
#include <QCryptographicHash>
#include <QHeaderView>
#include <QTreeWidget>
#include <QActionGroup>

// Constructor of MainWindow class
MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent), ui(new Ui::MainWindow), tcpSocket(new QTcpSocket(this)), session(nullptr), sftp_session(nullptr), settings("Sativa.inc", "SSHFiletransfer")
{
    ui->setupUi(this);
    this->installEventFilter(this);


    // --- Replace the designer-created QTreeWidgets with our drag/drop-enabled widgets ---
    {
        auto *oldLocal = ui->localFileTree;
        auto *oldRemote = ui->remoteFileTree;

        auto *newLocal = new FileTreeWidget(FileTreeWidget::Side::Local, oldLocal->parentWidget());
        newLocal->setObjectName(oldLocal->objectName());
        newLocal->setStyleSheet(oldLocal->styleSheet());
        newLocal->setHeaderLabel(oldLocal->headerItem() ? oldLocal->headerItem()->text(0) : QString("Local Files"));
        newLocal->header()->setStretchLastSection(true);

        auto *newRemote = new FileTreeWidget(FileTreeWidget::Side::Remote, oldRemote->parentWidget());
        newRemote->setObjectName(oldRemote->objectName());
        newRemote->setStyleSheet(oldRemote->styleSheet());
        newRemote->setHeaderLabel(oldRemote->headerItem() ? oldRemote->headerItem()->text(0) : QString("Remote Files"));
        newRemote->header()->setStretchLastSection(true);

        if (auto *lay = oldLocal->parentWidget()->layout()) {
            lay->replaceWidget(oldLocal, newLocal);
            lay->replaceWidget(oldRemote, newRemote);
        }

        oldLocal->deleteLater();
        oldRemote->deleteLater();

        ui->localFileTree = newLocal;
        ui->remoteFileTree = newRemote;

        // Make item icons visible
        ui->localFileTree->setIconSize(QSize(48, 48));
        ui->remoteFileTree->setIconSize(QSize(48, 48));
        // Force centered header text on the NEW widgets (the ones we just created)
        if (ui->localFileTree->headerItem())
            ui->localFileTree->headerItem()->setTextAlignment(0, Qt::AlignHCenter | Qt::AlignVCenter);
        if (ui->remoteFileTree->headerItem())
            ui->remoteFileTree->headerItem()->setTextAlignment(0, Qt::AlignHCenter | Qt::AlignVCenter);

        // Also force the header view alignment (some styles ignore headerItem alignment)
        ui->localFileTree->header()->setDefaultAlignment(Qt::AlignHCenter | Qt::AlignVCenter);
        ui->remoteFileTree->header()->setDefaultAlignment(Qt::AlignHCenter | Qt::AlignVCenter);

        // Stretch the single column so "centered" is visually centered over the whole view
        ui->localFileTree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        ui->remoteFileTree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    }
    fixFileTreeHeaderAlignment();

    ui->connectButton->setDefault(true);

    // Create and set the QGraphicsScene
    // QGraphicsScene *scene = new QGraphicsScene(this);
    // ui->graphicsView->setScene(scene);

    // Debugging output
    // qDebug() << "graphicsView initialized and scene set.";

    // Load an image from resources (check the file path in the .qrc file)
    // QPixmap pixmap(":/resources/cat.png");
    // if (pixmap.isNull()) {
    //    qDebug() << "Failed to load image ':/resources/cat.png'. Ensure it's in the resources.";
    // } else {
    //   QGraphicsPixmapItem *item = new QGraphicsPixmapItem(pixmap);
    //    scene->addItem(item);
    //    qDebug() << "Image successfully loaded and added to the scene.";
    //}

    // Initialize UI components and connections as needed
    ui->uploadProgressBar->setValue(0);
    ui->downloadProgressBar->setValue(0);

    ui->remoteFileTree->setContextMenuPolicy(Qt::CustomContextMenu);
    ui->localFileTree->setContextMenuPolicy(Qt::CustomContextMenu);

    ui->ipComboBox->setEditable(true);
    ui->ipComboBox->lineEdit()->setPlaceholderText("Host Address");

    ui->usernameComboBox->setEditable(true);
    ui->usernameComboBox->lineEdit()->setPlaceholderText("Username");


    ui->passwordLineEdit->setEchoMode(QLineEdit::Password);

    // Load login history on application start
    loadLoginDetails();

    // Setup context menu, signal connections, etc.
    connect(ui->remoteFileTree, &QTreeWidget::customContextMenuRequested, this, &MainWindow::on_remoteTreeContextMenuRequested);
    connect(ui->localFileTree, &QTreeWidget::customContextMenuRequested, this, &MainWindow::on_localTreeContextMenuRequested);
    connect(ui->ipComboBox, &QComboBox::editTextChanged, this, &MainWindow::updatePasswordField);
    connect(ui->usernameComboBox, &QComboBox::editTextChanged, this, &MainWindow::updatePasswordField);
    connect(ui->remoteFileTree, &QTreeWidget::itemClicked, this, &MainWindow::on_itemClicked);
    connect(ui->localFileTree, &QTreeWidget::itemClicked, this, &MainWindow::on_localItemClicked);

    // Drag & drop between local and remote trees.
    connect(static_cast<FileTreeWidget*>(ui->localFileTree), &FileTreeWidget::filesDropped,
            this, [this](FileTreeWidget::Side sourceSide, const QStringList &paths, const QString &targetDir) {
                // Dropped ON the local tree.
                if (sourceSide == FileTreeWidget::Side::Remote) {
                    for (const QString &remotePath : paths) {
                        const QString localTarget = QDir(targetDir).filePath(QFileInfo(remotePath).fileName());
                        downloadFile(remotePath, localTarget);
                    }
                }
            });

    connect(static_cast<FileTreeWidget*>(ui->remoteFileTree), &FileTreeWidget::filesDropped,
            this, [this](FileTreeWidget::Side sourceSide, const QStringList &paths, const QString &targetDir) {
                // Dropped ON the remote tree.
                if (sourceSide == FileTreeWidget::Side::Local) {
                    for (const QString &localPath : paths) {
                        QFileInfo fi(localPath);
                        if (fi.isDir()) {
                            QMessageBox::information(this, "Folder Upload",
                                                     "Folder uploads are not implemented yet.\n\n"
                                                     "You dragged: " + fi.fileName());
                            continue;
                        }
                        const QString remoteTarget = targetDir + "/" + fi.fileName();
                        uploadFile(localPath, remoteTarget);
                    }
                }
            });

    connect(ui->checkBox, &QCheckBox::checkStateChanged, this, [this]() {
        listRemoteFiles("/home/" + ui->usernameComboBox->currentText());
        listLocalFiles(QDir::homePath());
    });

    ui->connectButton->setStyleSheet(
        "QPushButton {"
        "   background-color: rgb(0, 12, 177);"  // Default color
        "   color: white;"               // Text color
        "   border: none;"
        "   padding: 5px 10px;"
        "   font-size: 16px;"
        "   border-radius: 5px;"
        "   transition: all 0.3s ease;"  // Smooth transition
        "}"
        "QPushButton:hover {"
        "   background-color: #070056;"  // Hover color
        "}"
        "QPushButton:pressed {"
        "   background-color: #2a63ff;"  // Pressed color
        "   padding: 9px 19px;"          // Slightly smaller size
        "}"
        );

    ui->savePasswordCheckBox->setStyleSheet(
        "QCheckBox::indicator {"
        "   width: 16px; height: 16px;"  // Explicit size
        "   border: 1px solid black;"   // Visible border
        "   background-color: white;"  // Visible background
        "}"
        "QCheckBox::indicator:checked {"
        "   background-color: blue;"
        "}"
        );

    ui->checkBox->setStyleSheet(
        "QCheckBox::indicator {"
        "   width: 16px; height: 16px;"  // Explicit size
        "   border: 1px solid black;"   // Visible border
        "   background-color: white;"  // Visible background
        "}"
        "QCheckBox::indicator:checked {"
        "   background-color: blue;"
        "}"
        );

    QHeaderView *header = ui->remoteFileTree->header();
    header->setStyleSheet("QHeaderView::section {"
                          "background-color: rgb(0, 12, 177);"  // Blue background
                          "color: rgb(255, 255, 255);"               // White text
                          "font-weight: bold;"           // Bold text
                          "font-size: 16px;"
                          "text-align: center;"         // Center text
                          "border: 1px solid #005499;"  // Slight border
                          "}");

    // Apply the same for localFileTree
    ui->localFileTree->header()->setStyleSheet(header->styleSheet());

    // Load saved icon size (default 64 because it forces the “good” theme icons)
    const int iconSize = settings.value("ui/iconSize", 48).toInt();
    ui->localFileTree->setIconSize(QSize(iconSize, iconSize));
    ui->remoteFileTree->setIconSize(QSize(iconSize, iconSize));

}

static bool isImageForThumb(const QFileInfo &fi)
{
    const QString ext = fi.suffix().toLower();
    return (ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "webp" ||
            ext == "bmp" || ext == "gif" || ext == "tif" || ext == "tiff" || ext == "svg");
}

static QIcon makeImageThumbIcon(const QString &path, int sizePx)
{
    QImageReader r(path);
    r.setAutoTransform(true);

    // Decode scaled for speed
    r.setScaledSize(QSize(sizePx, sizePx));

    QImage img = r.read();
    if (img.isNull()) return QIcon();

    QPixmap pm = QPixmap::fromImage(img);
    if (pm.isNull()) return QIcon();

    pm = pm.scaled(sizePx, sizePx, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    return QIcon(pm);
}

static bool isVideoForThumb(const QFileInfo &fi)
{
    const QString ext = fi.suffix().toLower();
    return (ext == "mp4" || ext == "mkv" || ext == "mov" || ext == "avi" ||
            ext == "webm" || ext == "m4v" || ext == "mpeg" || ext == "mpg" ||
            ext == "3gp");
}

static QString thumbCachePathFor(const QString &filePath, const QDateTime &lastModified)
{
    const QString cacheDir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/thumbs";
    QDir().mkpath(cacheDir);

    // Stable-ish key: path + lastModified
    QByteArray key = (filePath + "|" + lastModified.toString(Qt::ISODateWithMs)).toUtf8();
    const QString hash = QCryptographicHash::hash(key, QCryptographicHash::Sha1).toHex();

    return cacheDir + "/" + hash + ".png";
}

static QIcon makeVideoThumbIcon(const QFileInfo &fi, int sizePx)
{
    const QString tool = QStandardPaths::findExecutable("ffmpegthumbnailer");
    if (tool.isEmpty()) return QIcon();

    const QString outPng = thumbCachePathFor(fi.filePath(), fi.lastModified());

    // If cached and readable, use it
    if (QFileInfo::exists(outPng)) {
        QPixmap pm(outPng);
        if (!pm.isNull()) {
            pm = pm.scaled(sizePx, sizePx, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            return QIcon(pm);
        }
    }

    // Generate thumbnail into cache
    QStringList args;
    args << "-i" << fi.filePath()
         << "-o" << outPng
         << "-s" << QString::number(sizePx)
         << "-q" << "8"; // reasonable quality

    QProcess p;
    p.start(tool, args);
    if (!p.waitForFinished(2500)) { // timeout to avoid hanging
        p.kill();
        return QIcon();
    }

    if (!QFileInfo::exists(outPng)) return QIcon();

    QPixmap pm(outPng);
    if (pm.isNull()) return QIcon();

    pm = pm.scaled(sizePx, sizePx, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    return QIcon(pm);
}


bool MainWindow::eventFilter(QObject *watched, QEvent *event) {
    if (event->type() == QEvent::KeyPress) {
        QKeyEvent *keyEvent = static_cast<QKeyEvent *>(event);
        if (keyEvent->key() == Qt::Key_Return || keyEvent->key() == Qt::Key_Enter) {
            // Trigger Connect button's action
            ui->connectButton->click();
            return true; // Mark the event as handled
        }
    }

    // Pass the event to the base class for default handling
    return QMainWindow::eventFilter(watched, event);
}

// Destructor of MainWindow class
MainWindow::~MainWindow()
{
    delete ui;
    if (sftp_session) {
        libssh2_sftp_shutdown(sftp_session);
    }
    if (session) {
        libssh2_session_disconnect(session, "Normal Shutdown");
        libssh2_session_free(session);
    }
    libssh2_exit();
}

void MainWindow::fixFileTreeHeaderAlignment()
{
    auto fixOne = [](QTreeWidget* tree)
    {
        if (!tree) return;

        QHeaderView* h = tree->header();
        if (!h) return;

        // Center header text within its column
        h->setDefaultAlignment(Qt::AlignHCenter | Qt::AlignVCenter);

        // If you only have one visible column, stretching helps it look centered
        // across the whole tree area.
        h->setSectionResizeMode(0, QHeaderView::Stretch);
    };

    fixOne(ui->localFileTree);
    fixOne(ui->remoteFileTree);
}

void MainWindow::on_connectButton_clicked()
{
    QString host = ui->ipComboBox->currentText();
    QString user = ui->usernameComboBox->currentText();
    QString password = ui->passwordLineEdit->text();
    // Save login details, including the password if the checkbox is checked
    saveLoginDetails(host, user, ui->savePasswordCheckBox->isChecked() ? password : "");

    connectToServer(host, user, password);
}

void MainWindow::on_itemClicked(QTreeWidgetItem *item) {
    QString path = item->data(0, Qt::UserRole).toString();
    bool isDirectory = item->data(0, Qt::UserRole + 1).toBool();

    if (isDirectory) {
        listRemoteFiles(path); // Navigate to the clicked directory
    } else {
        if (QMessageBox::Yes == QMessageBox::question(this, "Download", "Download file: " + path + "?")) {
            QString downloadPath = QDir::homePath() + "/Downloads/" + item->text(0);
            downloadFile(path, downloadPath);  // Start the download
        }
    }
}

void MainWindow::on_localItemClicked(QTreeWidgetItem *item)
{
    QString path = item->data(0, Qt::UserRole).toString();  // Full path
    bool isDirectory = item->data(0, Qt::UserRole + 1).toBool();

    if (isDirectory) {
        listLocalFiles(path);  // Navigate into the local directory
    } else {
        if (QMessageBox::Yes == QMessageBox::question(this, "Upload", "Upload file: " + path + " to ~/Downloads on the remote server?")) {
            QString remoteUploadPath = "/home/" + ui->usernameComboBox->currentText() + "/Downloads/" + item->text(0);
            uploadFile(path, remoteUploadPath);  // Start the upload
        }
    }
}

void MainWindow::saveLoginDetails(const QString &host, const QString &user, const QString &password)
{
    settings.beginGroup(host + "/" + user);  // Store details by host/username

    // Update the password only if the "Save Password" checkbox is checked
    if (ui->savePasswordCheckBox->isChecked() && !password.isEmpty()) {
        settings.setValue("password", password);
    }

    settings.endGroup();

    // Store the IP and username in history
    QStringList ipHistory = settings.value("ipHistory").toStringList();
    if (!ipHistory.contains(host)) {
        ipHistory.append(host);
        settings.setValue("ipHistory", ipHistory);
    }

    QStringList userHistory = settings.value("userHistory").toStringList();
    if (!userHistory.contains(user)) {
        userHistory.append(user);
        settings.setValue("userHistory", userHistory);
    }
}

void MainWindow::loadLoginDetails()
{
    // Clear existing items to avoid duplicates
    ui->ipComboBox->clear();
    ui->usernameComboBox->clear();

    // Load IP history and fill the combobox
    QStringList ipHistory = settings.value("ipHistory").toStringList();
    ui->ipComboBox->addItems(ipHistory);

    // Load username history and fill the combobox
    QStringList userHistory = settings.value("userHistory").toStringList();
    ui->usernameComboBox->addItems(userHistory);

    // Ensure fields start empty
    ui->ipComboBox->setCurrentIndex(-1);
    ui->usernameComboBox->setCurrentIndex(-1);
    ui->passwordLineEdit->clear();
}

void MainWindow::updatePasswordField()
{
    QString host = ui->ipComboBox->currentText();
    QString user = ui->usernameComboBox->currentText();

    // Retrieve the password based on the host and username
    settings.beginGroup(host + "/" + user);
    QString savedPassword = settings.value("password", "").toString();
    settings.endGroup();

    if (!savedPassword.isEmpty()) {
        // Auto-fill the password if it exists
        ui->passwordLineEdit->setText(savedPassword);
    } else {
        // Clear the password field if no saved password
        ui->passwordLineEdit->clear();
    }
}

static QIcon iconForRemoteEntry(QWidget *w, const QString &fileName, bool isDir) {
    // Directories
    if (isDir) {
        QIcon folderIcon = QIcon::fromTheme("folder");
        if (!folderIcon.isNull()) return folderIcon;
        return w->style()->standardIcon(QStyle::SP_DirIcon);
    }

    // Guess MIME type from filename extension
    QMimeDatabase db;
    QMimeType mt = db.mimeTypeForFile(fileName, QMimeDatabase::MatchExtension);

    // Ask theme for the "right" icon for that MIME type
    // Example: "image/png" -> iconName might be "image-x-generic"
    QString iconName = mt.iconName();
    if (iconName.isEmpty())
        iconName = mt.genericIconName(); // sometimes only generic is filled

    QIcon icon = QIcon::fromTheme(iconName);

    // Fallback chain
    if (icon.isNull()) icon = QIcon::fromTheme("text-x-generic");
    if (icon.isNull()) icon = w->style()->standardIcon(QStyle::SP_FileIcon);

    return icon;
}

void MainWindow::connectToServer(const QString &host, const QString &user, const QString &password) {

    // Connect to SSH server via TCP
    tcpSocket->connectToHost(host, 22); // Connect to SSH port 22
    if (!tcpSocket->waitForConnected(5000)) { // Wait up to 5 seconds for connection
        QMessageBox::warning(this, "Connection Failed", "Unable to connect to SSH server.");
        return;
    }
    // Initialize libssh2
    if (libssh2_init(0)) {
        QMessageBox::critical(this, "Error", "Failed to initialize libssh2.");
        return;
    }
    // Create the libssh2 session
    session = libssh2_session_init();
    if (!session) {
        QMessageBox::critical(this, "Error", "Failed to initialize SSH session.");
        libssh2_exit();
        return;
    }

    // Get the socket descriptor
    int sock = tcpSocket->socketDescriptor();
    if (sock <= 0) {
        QMessageBox::critical(this, "Socket Error", "Invalid socket descriptor.");
        libssh2_session_free(session);
        libssh2_exit();
        return;
    }

    // Log supported algorithms for debugging
    qDebug() << "Supported KEX algorithms: " << libssh2_session_methods(session, LIBSSH2_METHOD_KEX);
    qDebug() << "Supported HostKey algorithms: " << libssh2_session_methods(session, LIBSSH2_METHOD_HOSTKEY);
    qDebug() << "Supported Crypt (CS): " << libssh2_session_methods(session, LIBSSH2_METHOD_CRYPT_CS);
    qDebug() << "Supported Crypt (SC): " << libssh2_session_methods(session, LIBSSH2_METHOD_CRYPT_SC);

    // Perform the SSH handshake
    int rc = libssh2_session_handshake(session, sock);
    if (rc) {
        char *errmsg;
        libssh2_session_last_error(session, &errmsg, nullptr, 0);
        qDebug() << "Handshake error code: " << rc;
        qDebug() << "libssh2 error message: " << errmsg;

        QMessageBox::critical(this, "SSH Handshake Error", "Unable to perform handshake.");
        libssh2_session_free(session);
        libssh2_exit();
        return;
    }

    // Retrieve the host key from the server
    size_t keyLen;
    int keyType;
    const char *hostKey = libssh2_session_hostkey(session, &keyLen, &keyType);
    if (!hostKey) {
        QMessageBox::warning(this, "Host Key Retrieval Failed", "Unable to retrieve host key.");
        libssh2_session_disconnect(session, "Host key retrieval failure");
        libssh2_session_free(session);
        libssh2_exit();
        return;
    }

    // Convert the host key to a fingerprint for display
    QByteArray fingerprint = QByteArray(hostKey, keyLen).toHex(':');
    QString fingerprintStr = QString("Fingerprint: %1").arg(QString(fingerprint));
    qDebug() << "Retrieved host key fingerprint: " << fingerprintStr;

    // Load known hosts
    LIBSSH2_KNOWNHOSTS *knownHosts = libssh2_knownhost_init(session);
    if (!knownHosts) {
        QMessageBox::critical(this, "Error", "Failed to initialize known hosts.");
        libssh2_session_disconnect(session, "Known hosts initialization failure");
        libssh2_session_free(session);
        libssh2_exit();
        return;
    }

    // Ensure the known_hosts file exists
    QFile knownHostsFile(QDir::homePath() + "/.ssh/known_hosts");

    if (!knownHostsFile.exists()) {
        QDir().mkpath(QDir::homePath() + "/.ssh");
        knownHostsFile.open(QIODevice::WriteOnly); // Create an empty file
        knownHostsFile.close();
    }

    // Read the known_hosts file
    libssh2_knownhost_readfile(knownHosts, knownHostsFile.fileName().toUtf8().data(), LIBSSH2_KNOWNHOST_FILE_OPENSSH);

    qDebug() << "Host key type:" << keyType << ", Key length:" << keyLen;

    // Check the retrieved host key against the known hosts file
    struct libssh2_knownhost *hostEntry;
    int checkResult = libssh2_knownhost_checkp(
        knownHosts,
        host.toUtf8().data(),
        22,
        hostKey,
        keyLen,
        LIBSSH2_KNOWNHOST_TYPE_PLAIN | LIBSSH2_KNOWNHOST_KEYENC_RAW,
        &hostEntry);

    // If the host key is not known, prompt the user to accept or reject
    if (checkResult != LIBSSH2_KNOWNHOST_CHECK_MATCH) {
        QString message = QString(
                              "The authenticity of host '%1' cannot be established.\n"
                              "%2\n"
                              "Do you want to continue connecting?")
                              .arg(host, fingerprintStr);

        QMessageBox::StandardButton response = QMessageBox::question(
            this, "New Host Key", message, QMessageBox::Yes | QMessageBox::No);

        if (response == QMessageBox::No) {
            libssh2_session_disconnect(session, "User declined host key");
            libssh2_session_free(session);
            libssh2_knownhost_free(knownHosts);
            libssh2_exit();
            return;
        }

        qDebug() << "Host key type:" << keyType << ", Key length:" << keyLen;
        // Add the host key to the known_hosts file

        // Determine the correct key type flag
        int keyFlag;
        if (keyType == LIBSSH2_HOSTKEY_TYPE_RSA) {
            keyFlag = LIBSSH2_KNOWNHOST_KEY_SSHRSA;
        } else if (keyType == LIBSSH2_HOSTKEY_TYPE_DSS) {
            keyFlag = LIBSSH2_KNOWNHOST_KEY_SSHDSS;
        } else if (keyType == LIBSSH2_HOSTKEY_TYPE_ECDSA_256) {
            keyFlag = LIBSSH2_KNOWNHOST_KEY_ECDSA_256;
        } else if (keyType == LIBSSH2_HOSTKEY_TYPE_ED25519) {
            keyFlag = LIBSSH2_KNOWNHOST_KEY_ED25519;
        } else {
            qDebug() << "Unsupported host key type:" << keyType;
            QMessageBox::warning(this, "Error", "Unsupported host key type.");
            return;
        }

        // Add the host key to the known hosts list
        int addResult = libssh2_knownhost_add(
            knownHosts,
            host.toUtf8().data(),
            nullptr,  // No resolved address
            hostKey,
            keyLen,
            LIBSSH2_KNOWNHOST_TYPE_PLAIN | LIBSSH2_KNOWNHOST_KEYENC_RAW | keyFlag,
            nullptr);

        if (addResult != 0) {
            qDebug() << "libssh2_knownhost_add failed. Error code:" << addResult;
            QMessageBox::warning(this, "Error", "Failed to add host key to known_hosts. Error code: " + QString::number(addResult));
            return;
        }

        // Save to the known_hosts file
        int writeResult = libssh2_knownhost_writefile(
            knownHosts,
            knownHostsFile.fileName().toUtf8().data(),
            LIBSSH2_KNOWNHOST_FILE_OPENSSH);

        if (writeResult != 0) {
            qDebug() << "libssh2_knownhost_writefile failed. Error code:" << writeResult;
            QMessageBox::warning(this, "Error", "Failed to write to known_hosts file. Error code: " + QString::number(writeResult));
        } else {
            qDebug() << "Successfully added host key to known_hosts.";
        }
    }
    libssh2_knownhost_free(knownHosts);

    // Authenticate user with the provided password
    if (libssh2_userauth_password(session, user.toUtf8().data(), password.toUtf8().data())) {
        QMessageBox::warning(this, "Authentication Failed", "Invalid username or password.");
        libssh2_session_disconnect(session, "Authentication failure");
        libssh2_session_free(session);
        libssh2_exit();
        return;
    }
    qDebug() << "User authentication succeeded.";

    // Initialize the SFTP session
    sftp_session = libssh2_sftp_init(session);
    if (!sftp_session) {
        rc = libssh2_session_last_errno(session);
        QMessageBox::warning(this, "SFTP Initialization Failed", "Error code: " + QString::number(rc));
        libssh2_session_disconnect(session, "SFTP session failure");
        libssh2_session_free(session);
        libssh2_exit();
        return;
    }
    qDebug() << "SFTP session initialized successfully.";

    // List remote and local files
    QString homeDir = "/home/" + user;
    listRemoteFiles(homeDir);
    listLocalFiles(QDir::homePath());
}

void MainWindow::listRemoteFiles(const QString &remotePath) {
    if (!sftp_session) {
        QMessageBox::warning(this, "Error", "SFTP session not initialized.");
        return;
    }

    LIBSSH2_SFTP_HANDLE *dirHandle = libssh2_sftp_opendir(sftp_session, remotePath.toUtf8().data());
    if (!dirHandle) {
        int err = libssh2_sftp_last_error(sftp_session);
        QMessageBox::warning(this, "Error",
                             "Unable to open remote directory: " + remotePath +
                                 "\nError code: " + QString::number(err));
        return;
    }

    struct FileItem {
        QString name;
        QString fullPath;
        bool isDirectory;
        bool isHidden;
    };

    QList<FileItem> fileList;

    char buffer[512];
    LIBSSH2_SFTP_ATTRIBUTES attrs;

    while (libssh2_sftp_readdir(dirHandle, buffer, sizeof(buffer), &attrs) > 0) {
        QString fileName = QString::fromUtf8(buffer);
        if (fileName == "..") continue;

        QString fullPath = remotePath + "/" + fileName;
        bool isHidden = fileName.startsWith(".");
        bool isDirectory = LIBSSH2_SFTP_S_ISDIR(attrs.permissions);

        fileList.append({fileName, fullPath, isDirectory, isHidden});
    }

    libssh2_sftp_closedir(dirHandle);

    bool showHidden = ui->checkBox->isChecked();

    std::sort(fileList.begin(), fileList.end(), [](const FileItem &a, const FileItem &b) {
        if (a.isDirectory != b.isDirectory) return a.isDirectory;
        if (a.isHidden != b.isHidden) return !a.isHidden;
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });

    ui->remoteFileTree->clear();

    // Theme icons (fallback to Qt standard icons)
    QIcon folderIcon = QIcon::fromTheme("folder");
    if (folderIcon.isNull()) folderIcon = style()->standardIcon(QStyle::SP_DirIcon);

    QIcon fileIcon = QIcon::fromTheme("text-x-generic");
    if (fileIcon.isNull()) fileIcon = style()->standardIcon(QStyle::SP_FileIcon);

    // Up item
    QTreeWidgetItem *upItem = new QTreeWidgetItem(ui->remoteFileTree);
    upItem->setText(0, "..");
    upItem->setIcon(0, folderIcon);
    upItem->setData(0, Qt::UserRole, remotePath + "/..");
    upItem->setData(0, Qt::UserRole + 1, true);

    for (const FileItem &file : fileList) {
        if (!showHidden && file.isHidden) continue;

        QTreeWidgetItem *item = new QTreeWidgetItem(ui->remoteFileTree);
        item->setText(0, file.name);
        item->setIcon(0, iconForRemoteEntry(this, file.name, file.isDirectory));
        item->setData(0, Qt::UserRole, file.fullPath);
        item->setData(0, Qt::UserRole + 1, file.isDirectory);
    }
}

// Helper function to list files in the local directory
void MainWindow::listLocalFiles(const QString &localPath) {
    ui->localFileTree->clear();

    QDir dir(localPath);
    bool showHidden = ui->checkBox->isChecked();

    QFileInfoList fileList = dir.entryInfoList(QDir::AllEntries | QDir::Hidden);

    struct FileItem {
        QString name;
        QString fullPath;
        bool isDirectory;
        bool isHidden;
        QFileInfo info;
    };

    QList<FileItem> sortedFileList;

    for (const QFileInfo &fileInfo : fileList) {
        QString fileName = fileInfo.fileName();
        if (fileName == "..") continue;

        sortedFileList.append({
            fileName,
            fileInfo.filePath(),
            fileInfo.isDir(),
            fileName.startsWith("."),
            fileInfo
        });
    }

    std::sort(sortedFileList.begin(), sortedFileList.end(), [](const FileItem &a, const FileItem &b) {
        if (a.isDirectory != b.isDirectory) return a.isDirectory;
        if (a.isHidden != b.isHidden) return !a.isHidden;
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });

    // Get folder icon from theme
    QIcon folderIcon = QIcon::fromTheme("folder");
    if (folderIcon.isNull()) folderIcon = style()->standardIcon(QStyle::SP_DirIcon);

    // Up item
    QTreeWidgetItem *upItem = new QTreeWidgetItem(ui->localFileTree);
    upItem->setText(0, "..");
    upItem->setIcon(0, folderIcon);
    upItem->setData(0, Qt::UserRole, dir.absolutePath() + "/..");
    upItem->setData(0, Qt::UserRole + 1, true);

    for (const FileItem &file : sortedFileList) {
        if (!showHidden && file.isHidden) continue;

        QTreeWidgetItem *item = new QTreeWidgetItem(ui->localFileTree);
        item->setText(0, file.name);

        // Always set the item metadata FIRST (so click handlers always see correct dir/file state)
        item->setData(0, Qt::UserRole, file.fullPath);
        item->setData(0, Qt::UserRole + 1, file.isDirectory);

        // Icons + thumbnails (local)
        if (file.isDirectory) {
            item->setIcon(0, folderIcon);
        } else {
            const int thumbSize = qMax(32, ui->localFileTree->iconSize().width());

            // Image thumbnail
            if (isImageForThumb(file.info)) {
                QIcon thumb = makeImageThumbIcon(file.fullPath, thumbSize);
                if (!thumb.isNull()) {
                    item->setIcon(0, thumb);
                } else {
                    item->setIcon(0, iconForRemoteEntry(this, file.name, false));
                }
            }
            // Video thumbnail
            else if (isVideoForThumb(file.info)) {
                QIcon vthumb = makeVideoThumbIcon(file.info, thumbSize);
                if (!vthumb.isNull()) {
                    item->setIcon(0, vthumb);
                } else {
                    item->setIcon(0, iconForRemoteEntry(this, file.name, false));
                }
            }
            // Normal file icon - use theme-aware icon lookup
            else {
                item->setIcon(0, iconForRemoteEntry(this, file.name, false));
            }
        }
    }
}

// Function to handle file upload
void MainWindow::uploadFile(const QString &localPath, const QString &remotePath)
{
    // Create a new thread and worker for the file upload
    QThread *thread = new QThread;
    FileTransferWorker *worker = new FileTransferWorker(sftp_session, session, this);
    worker->setUploadParams(localPath, remotePath);

    // Connect signals and slots for progress updates and error handling
    connect(thread, &QThread::started, worker, &FileTransferWorker::uploadFile);
    connect(worker, &FileTransferWorker::transferCompleted, this, [this, thread]() {
        QMessageBox::information(this, "Upload", "File uploaded successfully!");
        thread->quit();
    });
    connect(worker, &FileTransferWorker::errorOccurred, this, [this, thread](const QString &error) {
        QMessageBox::warning(this, "Error", error);
        thread->quit();
    });

    // Connect the progressUpdated signal to the progress bar
    connect(worker, &FileTransferWorker::progressUpdated, this, [this](qint64 bytesTransferred, qint64 totalBytes) {
        ui->uploadProgressBar->setMaximum(totalBytes);  // Set the progress bar maximum
        ui->uploadProgressBar->setValue(bytesTransferred);  // Update the progress bar value
    });

    // Cleanup when the thread finishes
    connect(thread, &QThread::finished, worker, &QObject::deleteLater);
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);

    thread->start();  // Start the thread
}

// Function to handle file download
void MainWindow::downloadFile(const QString &remotePath, const QString &localPath)
{
    // Create a new thread and worker for the file download
    QThread *thread = new QThread;
    FileTransferWorker *worker = new FileTransferWorker(sftp_session, session, this);
    worker->setDownloadParams(remotePath, localPath);

    // Connect signals and slots for progress updates and error handling
    connect(thread, &QThread::started, worker, &FileTransferWorker::downloadFile);
    connect(worker, &FileTransferWorker::transferCompleted, this, [this, thread]() {
        QMessageBox::information(this, "Download", "File downloaded successfully!");
        thread->quit();
    });
    connect(worker, &FileTransferWorker::errorOccurred, this, [this, thread](const QString &error) {
        QMessageBox::warning(this, "Error", error);
        thread->quit();
    });
    connect(worker, &FileTransferWorker::progressUpdated, this, [this](qint64 bytesTransferred, qint64 totalBytes) {
        ui->downloadProgressBar->setMaximum(totalBytes);
        ui->downloadProgressBar->setValue(bytesTransferred);
    });
    connect(thread, &QThread::finished, worker, &QObject::deleteLater);
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);

    thread->start();
}

void MainWindow::on_remoteTreeContextMenuRequested(const QPoint &pos)
{
    QTreeWidgetItem *item = ui->remoteFileTree->itemAt(pos);
    if (!item) return;  // If no item was clicked, do nothing

    QString path = item->data(0, Qt::UserRole).toString();  // This is the remote path
    bool isDirectory = item->data(0, Qt::UserRole + 1).toBool();

    QMenu contextMenu;


    // --- Icon Size submenu ---
    QMenu *iconSizeMenu = contextMenu.addMenu("Icon Size");
    QActionGroup *iconGroup = new QActionGroup(iconSizeMenu);
    iconGroup->setExclusive(true);

    const QList<int> sizes = {16, 32, 48, 64};
    const int current = ui->remoteFileTree->iconSize().width();

    for (int s : sizes) {
        QAction *a = iconSizeMenu->addAction(QString::number(s));
        a->setCheckable(true);
        a->setChecked(current == s);
        iconGroup->addAction(a);

        connect(a, &QAction::triggered, this, [this, s]() {
            ui->localFileTree->setIconSize(QSize(s, s));
            ui->remoteFileTree->setIconSize(QSize(s, s));
            settings.setValue("ui/iconSize", s);

            // repaint (and thumbnails will regenerate next time local list is built)
            ui->localFileTree->viewport()->update();
            ui->remoteFileTree->viewport()->update();
        });
    }

    contextMenu.addSeparator();

    const QString currentRemoteDir = ui->remoteFileTree->property("currentDir").toString();
    const QString parentDir = QFileInfo(path).absolutePath();

    // --- Transfer actions ---
    QAction *downloadAction = contextMenu.addAction(isDirectory ? "Download directory as .zip..." : "Download...");
    QAction *uploadHereAction = contextMenu.addAction("Upload file here...");

    contextMenu.addSeparator();

    // --- File operations (remote) ---
    QAction *newFolderAction = contextMenu.addAction("New folder...");
    QAction *renameAction = contextMenu.addAction("Rename...");
    QAction *deleteAction = contextMenu.addAction("Delete");

    contextMenu.addSeparator();

    QAction *copyPathAction = contextMenu.addAction("Copy path");
    QAction *refreshAction = contextMenu.addAction("Refresh");

    // Download
    connect(downloadAction, &QAction::triggered, this, [this, path, isDirectory]() {
        if (isDirectory) {
            QString localDir = QFileDialog::getExistingDirectory(this, "Select destination directory");
            if (!localDir.isEmpty()) {
                QString dirName = QFileInfo(path).fileName();
                QString localZipPath = localDir + "/" + dirName + ".zip";
                downloadZippedDirectory(path, localZipPath);
            }
        } else {
            QString downloadPath = QFileDialog::getSaveFileName(this, "Save file as", QFileInfo(path).fileName());
            if (!downloadPath.isEmpty()) downloadFile(path, downloadPath);
        }
    });

    // Upload into the directory that was right-clicked (or its parent if it's a file).
    connect(uploadHereAction, &QAction::triggered, this, [this, isDirectory, path, parentDir]() {
        const QString targetDir = isDirectory ? path : parentDir;
        const QString local = QFileDialog::getOpenFileName(this, "Select file to upload");
        if (local.isEmpty()) return;
        const QString remote = targetDir + "/" + QFileInfo(local).fileName();
        uploadFile(local, remote);
    });

    // New folder
    connect(newFolderAction, &QAction::triggered, this, [this, currentRemoteDir]() {
        bool ok = false;
        const QString name = QInputDialog::getText(this, "New folder", "Folder name:", QLineEdit::Normal, "New Folder", &ok);
        if (!ok || name.trimmed().isEmpty()) return;

        const QString fullPath = currentRemoteDir + "/" + name.trimmed();
        QByteArray out;
        if (runRemoteCommand(QString("mkdir -p \"%1\"").arg(fullPath), &out)) {
            listRemoteFiles(currentRemoteDir);
        }
    });

    // Rename
    connect(renameAction, &QAction::triggered, this, [this, path, parentDir, currentRemoteDir]() {
        bool ok = false;
        const QString oldName = QFileInfo(path).fileName();
        const QString newName = QInputDialog::getText(this, "Rename", "New name:", QLineEdit::Normal, oldName, &ok);
        if (!ok || newName.trimmed().isEmpty() || newName == oldName) return;

        const QString newPath = parentDir + "/" + newName.trimmed();
        QByteArray out;
        if (runRemoteCommand(QString("mv -f \"%1\" \"%2\"").arg(path, newPath), &out)) {
            listRemoteFiles(currentRemoteDir.isEmpty() ? parentDir : currentRemoteDir);
        }
    });

    // Delete
    connect(deleteAction, &QAction::triggered, this, [this, path, isDirectory, currentRemoteDir, parentDir]() {
        const auto btn = QMessageBox::question(this, "Delete", QString("Delete '%1'?\n\nThis removes it from the remote server.")
                                                   .arg(QFileInfo(path).fileName()));
        if (btn != QMessageBox::Yes) return;

        QByteArray out;
        const QString cmd = isDirectory
                                ? QString("rm -rf -- \"%1\"").arg(path)
                                : QString("rm -f -- \"%1\"").arg(path);
        if (runRemoteCommand(cmd, &out)) {
            listRemoteFiles(currentRemoteDir.isEmpty() ? parentDir : currentRemoteDir);
        }
    });

    connect(copyPathAction, &QAction::triggered, this, [path]() {
        QApplication::clipboard()->setText(path);
    });
    connect(refreshAction, &QAction::triggered, this, [this, currentRemoteDir]() {
        if (!currentRemoteDir.isEmpty()) listRemoteFiles(currentRemoteDir);
    });

    contextMenu.exec(ui->remoteFileTree->viewport()->mapToGlobal(pos));
}

void MainWindow::on_localTreeContextMenuRequested(const QPoint &pos)
{
    QTreeWidgetItem *item = ui->localFileTree->itemAt(pos);
    if (!item) return;

    const QString path = item->data(0, Qt::UserRole).toString();
    const bool isDirectory = item->data(0, Qt::UserRole + 1).toBool();
    const QString currentLocalDir = ui->localFileTree->property("currentDir").toString();
    const QString parentDir = QFileInfo(path).absolutePath();

    QMenu menu;

    // --- Icon Size submenu ---
    QMenu *iconSizeMenu = menu.addMenu("Icon Size");
    QActionGroup *iconGroup = new QActionGroup(iconSizeMenu);
    iconGroup->setExclusive(true);

    const QList<int> sizes = {16, 32, 48, 64};
    const int current = ui->localFileTree->iconSize().width();

    for (int s : sizes) {
        QAction *a = iconSizeMenu->addAction(QString::number(s));
        a->setCheckable(true);
        a->setChecked(current == s);
        iconGroup->addAction(a);

        connect(a, &QAction::triggered, this, [this, s]() {
            ui->localFileTree->setIconSize(QSize(s, s));
            ui->remoteFileTree->setIconSize(QSize(s, s));
            settings.setValue("ui/iconSize", s);

            ui->localFileTree->viewport()->update();
            ui->remoteFileTree->viewport()->update();

            // Optional: if you store current dir in a property, refresh local thumbnails at new size
            const QString cur = ui->localFileTree->property("currentDir").toString();
            if (!cur.isEmpty()) listLocalFiles(cur);
        });
    }

    menu.addSeparator();

    QAction *openAction = menu.addAction(isDirectory ? "Open" : "Open");
    QAction *revealAction = menu.addAction("Show in File Manager");
    QAction *uploadHereAction = menu.addAction("Upload to remote...");

    menu.addSeparator();

    QAction *newFolderAction = menu.addAction("New folder...");
    QAction *renameAction = menu.addAction("Rename...");
    QAction *trashAction = menu.addAction("Move to Trash");
    QAction *deleteAction = menu.addAction("Delete permanently");

    menu.addSeparator();
    QAction *compressAction = menu.addAction("Compress to .zip...");
    QAction *copyPathAction = menu.addAction("Copy path");
    QAction *refreshAction = menu.addAction("Refresh");

    connect(openAction, &QAction::triggered, this, [this, path, isDirectory]() {
        if (isDirectory) listLocalFiles(path);
        else QDesktopServices::openUrl(QUrl::fromLocalFile(path));
    });

    connect(revealAction, &QAction::triggered, this, [path, isDirectory]() {
        const QString dir = isDirectory ? path : QFileInfo(path).absolutePath();
        QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
    });

    connect(uploadHereAction, &QAction::triggered, this, [this, path, isDirectory, parentDir]() {
        if (!sftp_session) {
            QMessageBox::information(this, "Not connected", "Connect to a server first.");
            return;
        }
        if (isDirectory) {
            QMessageBox::information(this, "Upload", "Folder uploads are not implemented yet.");
            return;
        }

        const QString remoteDir = ui->remoteFileTree->property("currentDir").toString();
        if (remoteDir.isEmpty()) {
            QMessageBox::information(this, "Upload", "Remote folder is unknown. Click a remote folder first.");
            return;
        }
        const QString remotePath = remoteDir + "/" + QFileInfo(path).fileName();
        uploadFile(path, remotePath);
    });

    connect(newFolderAction, &QAction::triggered, this, [this, currentLocalDir]() {
        bool ok = false;
        const QString name = QInputDialog::getText(this, "New folder", "Folder name:", QLineEdit::Normal, "New Folder", &ok);
        if (!ok || name.trimmed().isEmpty()) return;
        QDir d(currentLocalDir);
        if (!d.mkdir(name.trimmed())) {
            QMessageBox::warning(this, "New folder", "Could not create folder.");
        }
        listLocalFiles(currentLocalDir);
    });

    connect(renameAction, &QAction::triggered, this, [this, path, parentDir, currentLocalDir]() {
        bool ok = false;
        const QString oldName = QFileInfo(path).fileName();
        const QString newName = QInputDialog::getText(this, "Rename", "New name:", QLineEdit::Normal, oldName, &ok);
        if (!ok || newName.trimmed().isEmpty() || newName == oldName) return;
        const QString newPath = QDir(parentDir).filePath(newName.trimmed());
        if (!QFile::rename(path, newPath)) {
            QMessageBox::warning(this, "Rename", "Rename failed.");
        }
        listLocalFiles(currentLocalDir.isEmpty() ? parentDir : currentLocalDir);
    });

    connect(trashAction, &QAction::triggered, this, [this, path, currentLocalDir, parentDir]() {
        if (!moveToTrashLocal(path)) {
            QMessageBox::warning(this, "Trash", "Could not move to trash.");
        }
        listLocalFiles(currentLocalDir.isEmpty() ? parentDir : currentLocalDir);
    });

    connect(deleteAction, &QAction::triggered, this, [this, path, isDirectory, currentLocalDir, parentDir]() {
        const auto btn = QMessageBox::warning(this, "Delete permanently",
                                              "This will permanently delete the selection.\n\nContinue?",
                                              QMessageBox::Yes | QMessageBox::No);
        if (btn != QMessageBox::Yes) return;

        bool ok = false;
        if (isDirectory) {
            QDir dir(path);
            ok = dir.removeRecursively();
        } else {
            ok = QFile::remove(path);
        }

        if (!ok) QMessageBox::warning(this, "Delete", "Delete failed.");
        listLocalFiles(currentLocalDir.isEmpty() ? parentDir : currentLocalDir);
    });

    connect(compressAction, &QAction::triggered, this, [this, path, isDirectory]() {
        const QString defaultName = QFileInfo(path).fileName() + ".zip";
        const QString outZip = QFileDialog::getSaveFileName(this, "Save zip as", QDir::home().filePath(defaultName), "Zip files (*.zip)");
        if (outZip.isEmpty()) return;

        QStringList args;
        if (isDirectory) {
            const QString parent = QFileInfo(path).absolutePath();
            const QString base = QFileInfo(path).fileName();
            args << "-r" << outZip << base;
            QProcess p;
            p.setWorkingDirectory(parent);
            p.start("zip", args);
            p.waitForFinished(-1);
            if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
                QMessageBox::warning(this, "Compress", "zip command failed. Is 'zip' installed?");
            }
        } else {
            args << outZip << path;
            QProcess p;
            p.start("zip", args);
            p.waitForFinished(-1);
            if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
                QMessageBox::warning(this, "Compress", "zip command failed. Is 'zip' installed?");
            }
        }
    });

    connect(copyPathAction, &QAction::triggered, this, [path]() {
        QApplication::clipboard()->setText(path);
    });
    connect(refreshAction, &QAction::triggered, this, [this, currentLocalDir]() {
        if (!currentLocalDir.isEmpty()) listLocalFiles(currentLocalDir);
    });

    menu.exec(ui->localFileTree->viewport()->mapToGlobal(pos));
}

// Function to zip a directory on the remote server
bool MainWindow::zipRemoteDirectory(const QString &remoteDirPath, const QString &remoteZipPath) {
    LIBSSH2_CHANNEL *channel = libssh2_channel_open_session(session);
    if (!channel) {
        QMessageBox::warning(this, "Error", "Failed to open SSH channel.");
        return false;
    }

    // Get the parent directory and target directory name
    QString parentDir = QFileInfo(remoteDirPath).absolutePath();
    QString targetDir = QFileInfo(remoteDirPath).fileName();

    // Check if the remoteZipPath already has ".zip"
    QString finalZipPath = remoteZipPath.endsWith(".zip") ? remoteZipPath : remoteZipPath + ".zip";

    // Change to the parent directory and zip the target directory
    QString command = QString("cd \"%1\" && zip -r \"%2\" \"%3\"")
                          .arg(parentDir, finalZipPath, targetDir);
    qDebug() << "Executing command on server:" << command;

    int rc = libssh2_channel_exec(channel, command.toUtf8().data());
    if (rc != 0) {
        QMessageBox::warning(this, "Error", "Failed to execute zip command on the server.");
        libssh2_channel_close(channel);
        libssh2_channel_free(channel);
        return false;
    }

    // Read command output for debugging
    QByteArray output;
    char buffer[1024];
    while (true) {
        ssize_t bytesRead = libssh2_channel_read(channel, buffer, sizeof(buffer));
        if (bytesRead > 0) {
            output.append(buffer, bytesRead);
        } else if (bytesRead == LIBSSH2_ERROR_EAGAIN) {
            continue; // Non-blocking mode, retry
        } else {
            break; // End of output
        }
    }

    qDebug() << "Command output:" << output;

    // Wait for the command to complete
    libssh2_channel_wait_closed(channel);
    libssh2_channel_free(channel);

    return true;
}

void MainWindow::downloadZippedDirectory(const QString &remoteDirPath, const QString &localDirPath)
{
    // Define the remote zip path (e.g., remoteDirPath.zip) on the remote server
    QString remoteZipPath = remoteDirPath + ".zip";

    // Zip the directory on the remote server
    if (!zipRemoteDirectory(remoteDirPath, remoteZipPath)) {
        return;  // Zip failed, return early
    }

    // Choose where to save the local zip file (on your local machine)
    QString localZipPath = QFileDialog::getSaveFileName(this, "Save Zip As", localDirPath);
    if (localZipPath.isEmpty()) return;  // User canceled, return early

    // Now, download the remote zip file using the correct remote path
    downloadFile(remoteZipPath, localZipPath);
}

// --- Helpers ---
bool MainWindow::runRemoteCommand(const QString &command, QByteArray *stdOut)
{
    if (!session) {
        QMessageBox::warning(this, "Remote Command", "Not connected.");
        return false;
    }

    LIBSSH2_CHANNEL *channel = libssh2_channel_open_session(session);
    if (!channel) {
        QMessageBox::warning(this, "Remote Command", "Failed to open SSH channel.");
        return false;
    }

    const int rc = libssh2_channel_exec(channel, command.toUtf8().constData());
    if (rc != 0) {
        libssh2_channel_close(channel);
        libssh2_channel_free(channel);
        QMessageBox::warning(this, "Remote Command", "Failed to execute command on remote server.\n\n" + command);
        return false;
    }

    QByteArray output;
    char buffer[1024];
    while (true) {
        const ssize_t bytesRead = libssh2_channel_read(channel, buffer, sizeof(buffer));
        if (bytesRead > 0) {
            output.append(buffer, bytesRead);
        } else if (bytesRead == LIBSSH2_ERROR_EAGAIN) {
            continue;
        } else {
            break;
        }
    }

    libssh2_channel_wait_closed(channel);
    libssh2_channel_free(channel);

    if (stdOut) *stdOut = output;
    return true;
}

bool MainWindow::moveToTrashLocal(const QString &path)
{
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
    // Qt provides a trash helper on many desktops.
    if (QFile::moveToTrash(path)) {
        return true;
    }
#endif

    // Fallback: try 'gio trash' (GNOME/KDE typically have it).
    QProcess p;
    p.start("gio", {"trash", path});
    if (p.waitForFinished(3000) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0) {
        return true;
    }

    // Last resort: move into freedesktop Trash location.
    const QString trashFilesDir = QDir::homePath() + "/.local/share/Trash/files";
    QDir().mkpath(trashFilesDir);

    QFileInfo fi(path);
    QString target = QDir(trashFilesDir).filePath(fi.fileName());
    // Avoid name collisions
    int i = 1;
    while (QFileInfo::exists(target)) {
        target = QDir(trashFilesDir).filePath(fi.completeBaseName() + QString("_%1").arg(i++) + "." + fi.suffix());
    }

    return QFile::rename(path, target);
}
