# iDroid 自动化管理分支

此分支仅存放工作流和维护脚本。
main：纯 tiann/iDroid:main 官方镜像。
custom：个人二次开发代码，安全 Rebase main。
automation：默认分支，承载 GitHub 定时任务。

三分支迁移部署中；先验证 GitHub 是否实际派发 schedule 事件。
不操作用户的本地开发源码。